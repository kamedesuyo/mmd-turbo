# mmd-turbo

MikuMikuDance (MMD) + MMEffect (MME) の重たいシーンを軽くする、軽量エンジン高速化プラグインです。  
GPU メーカーや特殊な CPU 拡張命令に依存せず、描画結果を変えずに CPU ボトルネック（`ANIMATEDTEXTURE` の重複デコード・D3D9 の冗長ステート発行）を削減します。

## ダウンロード

👉 **[Releases ページから最新の ZIP をダウンロード](https://github.com/kamedesuyo/mmd-turbo/releases/latest)**

※ZIP の中に **`mmd-plugin-loader用`** と **`単体導入用`** の両方が入っています。

## 動作環境

- **MikuMikuDance v9.32 (64bit 版)**
- **MMEffect v0.37 (64bit 版)**
- `MMDModern`（`dsound.dll`）は**必須ではありません**（入っていない環境でもそのまま動作し、入っている環境でも干渉せず共存できます）

## 導入方法

※導入前に、念のため既存の MMD フォルダ（特に `x64\d3d9.dll`）のバックアップをおすすめします。

### パターン A：`mmd-plugin-loader` と一緒に使う（おすすめ・他プラグインと共存）

`mmd-frame-drop` など他のプラグインと併用する場合はこちらが簡単です。

1. 先に [mmd-plugin-loader](https://github.com/kamedesuyo/mmd-plugin-loader/releases/latest) の `x64\d3d9.dll` を MMD の `x64\` フォルダへ入れます。
2. 本ツールの ZIP 内 **`mmd-plugin-loader用`** フォルダの中身を、`MikuMikuDance.exe` があるフォルダへコピーします。

```text
MikuMikuDance_v932x64/
├── MikuMikuDance.exe
├── d3d9.dll                 ← MME の d3d9.dll（そのまま残す）
├── MMD_Turbo.ini            ← 任意（設定を変えたい場合のみ）
└── x64/
    ├── d3d9.dll             ← mmd-plugin-loader の d3d9.dll
    └── plugins/
        └── mmd-turbo.dll    ← ★ここへ配置
```

### パターン B：単体で使う（`mmd-turbo` だけ入れる場合）

1. 本ツールの ZIP 内 **`単体導入用`** フォルダの中身を、`MikuMikuDance.exe` があるフォルダへコピーします。

```text
MikuMikuDance_v932x64/
├── MikuMikuDance.exe
├── d3d9.dll                 ← MME の d3d9.dll（そのまま残す）
├── MMD_Turbo.ini            ← 任意
└── x64/
    └── d3d9.dll             ← ★単体導入用の d3d9.dll を配置
```

## 設定 (`MMD_Turbo.ini`)

初期設定のままでそのまま高速化が有効になります。細かく調整したい場合のみ `MMD_Turbo.ini` を編集してください。

- `Enable=1` : プラグイン全体の ON/OFF（`0` で無効化）
- `AnimTextureAccel=1` : MME `ANIMATEDTEXTURE`（GIF / APNG 等）の共有キャッシュ＆高速転送
- `AnimCacheMaxMB=256` : デコード済みフレームキャッシュの最大メモリ量（MB）
- `StateFilter=1` / `LazyFlush=1` : D3D9 冗長ステート・定数の遅延フラッシュ最適化
- `StatsLog=0` : `1` にすると削減統計を `MMD_Turbo_stats.log` に出力（通常は `0` 推奨）
- `NextD3D9=` : 単体導入時に別の `x64\d3d9.dll` へ手動接続する場合のみ指定（`mmd-plugin-loader` 利用時は空欄のまま）

## アンインストール方法

配置した `x64\plugins\mmd-turbo.dll`（単体導入時は `x64\d3d9.dll`）と `MMD_Turbo.ini`（および生成された `MMD_Turbo_stats.log`）を削除すれば元の状態に戻ります。

## 利用規約・免責事項

- **動画・静止画・配信等での利用**: 商用・非商用を問わず自由にご利用いただけます。クレジット表記・コンテンツツリー登録は任意です（記載いただけると嬉しいです）。
- **改変・ビルド**: ソースコードは MIT License に従い、改変・再ビルド可能です。
- **再配布**: 配布バイナリの無断再配布・自作発言はご遠慮ください。紹介いただく際は配布元リンクをご案内ください。
- **禁止事項**: 公序良俗に反する利用、他者への誹謗中傷、政治・宗教プロパガンダ目的での利用はご遠慮ください。
- **免責事項**: 本ツールの使用によって生じたいかなる損害・データ破損等についても、作者は一切の責任を負いません。必ずバックアップを取ったうえで自己責任にてご利用ください。

## 配布者・連絡先

- かめのこ（[@Kamenoko_MMD](https://x.com/Kamenoko_MMD)）
- 不具合報告の際は、MMD / MME のバージョン、併用プラグイン、再現手順を添えてご連絡ください。

---

## 開発者向け情報

### 主な最適化の仕組み
1. **MME `ANIMATEDTEXTURE` アクセラレータ (`src/anim_tex_accel.h`)**: `MMEffect.dll` の GDI+ IAT フック、8.3MB ピクセルバッファ再利用プール、64bit ストリームハッシュ、ヒット時の PNG ストリーム読み込みスキップ、`GdipBitmapLockBits` 直接転送。
2. **D3D9 True Lazy State Flush (`src/d3d9_state_filter.h`)**: 64bit dirty ビットマスクによる Draw 直前フラッシュ、パス間ステート／定数相殺、`Get*` シャドウ即返却、`IDirect3DStateBlock9` 差分適用。

### ビルド・テスト

MinGW-w64 x64 (`g++`) と PowerShell で実行します。

```powershell
.\build.ps1 -Test
```
