# mmd-turbo 設計書

## 目的
MikuMikuDance v9.32 x64 + MMEffect v0.37 x64 の実測（`R_research/audit-summary.md`）で判明した 2 大 CPU ボトルネックを、GPU ベンダー・CPU 拡張命令非依存の軽量 `x64\d3d9.dll` プロキシ（C++17 / MinGW-w64 x64）で削減する。

1. **MME `ANIMATEDTEXTURE`（実測 24.62 ms/f, 33.2%）**: 同一アニメ画像の複数 FX/RT 参照による重複デコードとメインスレッド同期 WIC デコードを排除。
2. **D3D9 冗長ステート発行（実測 22.38 ms/f, 30.2%）**: 39 パス / 約 6,857 DIP で繰り返される `ID3DXEffect` の冗長なステート・定数設定をフィルタ。

## アーキテクチャ

### 1. プロキシ ＆ チェーンロード (`mmd_turbo.cpp`, `config.h`)
- ロード経路: `MikuMikuDance.exe -> .\d3d9.dll (MME) -> MMEffect.dll -> .\x64\d3d9.dll (mmd-turbo) -> NextD3D9 または System32\d3d9.dll`
- `MMD_Turbo.ini` は実行ディレクトリ（`MikuMikuDance.exe` 横）を優先し、無ければ `x64\d3d9.dll` 横から読み込む。
- `NextD3D9` が指定されていれば相対パス（DLL ディレクトリ → EXE ディレクトリ）または絶対パスでロードし、未指定・失敗時は `System32\d3d9.dll` へフォールバックする。
- `Enable=0` の場合は透過パススルーとして動作し、`MMDModern` (`dsound.dll`) や `mmd-frame-drop` / DXVK と共存できる。

### 2. 柱①: MME `ANIMATEDTEXTURE` アクセラレータ (`anim_tex_accel.h`)
- `Direct3DCreate9` / `CreateDevice` 時点で `MMEffect.dll` の PE IAT（`gdiplus.dll`）をバージョン非依存でパッチする。
  - フック対象: `GdipLoadImageFromFile`, `GdipImageSelectActiveFrame`, `GdipCreateBitmapFromScan0`, `GdipGetImageGraphicsContext`, `GdipGraphicsClear`, `GdipDrawImageI`, `GdipFlush`, `GdipDeleteGraphics`, `GdipDisposeImage`
- **共有キー**: `(正規化小文字フルパス, ファイルサイズ, 最終更新時刻, FrameDimension GUID, FrameIndex)` により、`MaterialMap` と `LinearDepthMapRT` 等の複数 `GpImage*` 間でデコード済み `32bppARGB` バッファを共有する。
- **遅延選択と高速転送**:
  - マルチフレーム画像への `GdipImageSelectActiveFrame` は実 GDI+ 呼び出しを遅延し、次フレーム（`AnimPrefetchFrames` 件）を専用ワーカースレッドへ非同期先読みキュー投入する。
  - `GdipDrawImageI` 時に描画先が `CreateBitmapFromScan0`（`PixelFormat32bppARGB`）・透明黒クリア済み・初回描画・原点 `(0,0)`・同寸・`SourceOver`/`SourceCopy`・単位ワールド変換であることを検証。
  - キャッシュヒット時は行単位 `memcpy` で直接転送して終了。ミス時は元 GDI+ で描画後に `scan0` からキャッシュへ登録（上限 `AnimCacheMaxMB` の LRU 管理）。
  - 上記条件を 1 つでも満たさない場合は遅延中の `SelectActiveFrame` を反映したうえで必ず元の GDI+ へフォールバックする。
- **ワーカースレッド安全性**: `DllMain` ではスレッドを起動せず初回利用時に遅延起動する。GDI+ の `GpImage*` は非スレッドセーフなため、ワーカーはファイルごとに独立した `GpImage*` を保持してデコードする。

### 3. 柱②: D3D9 Lazy State Filter ＆ StateBlock ラップ (`d3d9_state_filter.h`)
- `IDirect3DDevice9` ラッパーにシャドウ状態を保持し、以下をフィルタする:
  - `SetRenderState` (0..255), `SetSamplerState` (0..15 + DMAP/Vertex 256..260), `SetTextureStageState` (0..7)
  - `SetTexture`, `SetVertexShader`, `SetPixelShader`, `SetVertexDeclaration`, `SetFVF`, `SetIndices`, `SetStreamSource` (0..15)
  - `SetVertexShaderConstantF/I/B`, `SetPixelShaderConstantF/I/B`: ビット単位 `memcmp` で変更がある最小連続レンジ `[firstDirty, lastDirty]` のみ転送。
- **D3D9 仕様整合**:
  - `SetFVF` ↔ `SetVertexDeclaration` は相互に相手のシャドウを無効化。
  - `DrawPrimitiveUP` は Stream 0、`DrawIndexedPrimitiveUP` は Stream 0 と Indices のシャドウを無効化。
  - `Reset` 時は全シャドウ状態と記録中フラグを無条件に無効化。
- **`IDirect3DStateBlock9` ラップ**:
  - `BeginStateBlock`〜`EndStateBlock` 中はシャドウ状態を変更せず実デバイスへ無条件透過し、同時に記録されたステート（COM オブジェクトは `AddRef` 保持）と未追跡ステートの有無を記録する。
  - `Apply()` 時は `StateBlockDiffApply=1` かつ未追跡ステートが無いカスタムブロックなら、記録内容を自前のフィルタ付き `Set*` 経由で差分適用する。それ以外（`CreateStateBlock(ALL/PIXEL/VERTEX)` や未追跡ステートを含むブロック）は実 `Apply()` を呼び出したうえで影響範囲のシャドウを確実に無効化する。

## ファイル構成
- `mmd_turbo.cpp`: DLL エントリ、`NextD3D9` チェーンロード、`Factory`/`Device` COM ラッパー
- `config.h`: `MMD_Turbo.ini` 読み込み
- `d3d9_state_filter.h`: シャドウステートフィルタ・`StateBlock` ラッパー
- `anim_tex_accel.h`: GDI+ IAT フック・共有 LRU キャッシュ・非同期先読みワーカー
- `IDirect3D9.inc`, `IDirect3DDevice9.inc`: COM メソッド転送定義
- `MMD_Turbo.ini`: 既定設定ファイル
- `build.ps1`: ビルドおよび `-Test` 実行スクリプト
- `T_mmd_turbo.cpp`: モック D3D9 および実 GDI+ マルチフレーム GIF を用いた自動テスト
- `H_README.md`: 一般ユーザー向け説明書
