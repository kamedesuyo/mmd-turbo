#include <windows.h>
#include <objbase.h>
#include <d3d9.h>
#include <gdiplus.h>

#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <cwchar>
#include <filesystem>
#include <fstream>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#include "anim_tex_accel.h"
#include "config.h"
#include "d3d9_state_filter.h"

namespace {

using namespace mmd_turbo;

int g_failures = 0;

#define CHECK(cond, msg)                                                                                          \
    do {                                                                                                          \
        if (!(cond)) {                                                                                            \
            std::fprintf(stderr, "[FAIL] %s:%d: %s\n", __FILE__, __LINE__, msg);                                  \
            ++g_failures;                                                                                         \
        }                                                                                                         \
    } while (0)

struct MockState {
    std::array<DWORD, kMaxRenderStates> rs{};
    std::array<std::array<DWORD, kMaxSamplerStates>, kMaxSamplers> samp{};
    std::array<std::array<DWORD, kMaxTexStageStates>, kMaxTexStages> tss{};
    std::array<IDirect3DBaseTexture9 *, kMaxSamplers> tex{};
    IDirect3DVertexShader9 *vs = nullptr;
    IDirect3DPixelShader9 *ps = nullptr;
    IDirect3DVertexDeclaration9 *decl = nullptr;
    DWORD fvf = 0;
    IDirect3DIndexBuffer9 *indices = nullptr;
    std::array<StreamBinding, kMaxStreams> streams{};
    std::array<float, kMaxVsConstF * 4> vsConstF{};
    std::array<float, kMaxPsConstF * 4> psConstF{};
    std::array<int, kMaxConstI * 4> vsConstI{};
    std::array<int, kMaxConstI * 4> psConstI{};
    std::array<WINBOOL, kMaxConstB> vsConstB{};
    std::array<WINBOOL, kMaxConstB> psConstB{};
    D3DVIEWPORT9 viewport{};
};

struct MockCounters {
    uint64_t setRS = 0;
    uint64_t setSamp = 0;
    uint64_t setTSS = 0;
    uint64_t setTex = 0;
    uint64_t setVS = 0;
    uint64_t setPS = 0;
    uint64_t setDecl = 0;
    uint64_t setFVF = 0;
    uint64_t setIndices = 0;
    uint64_t setStream = 0;
    uint64_t setVsConstF = 0;
    uint64_t setVsConstFRegs = 0;
    uint64_t setPsConstF = 0;
    uint64_t setPsConstFRegs = 0;
    uint64_t setVsConstI = 0;
    uint64_t setPsConstI = 0;
    uint64_t setVsConstB = 0;
    uint64_t setPsConstB = 0;
    uint64_t lastVsConstFStart = 0;
    uint64_t lastVsConstFCount = 0;
    uint64_t sbApply = 0;
    uint64_t sbCapture = 0;
    uint64_t resets = 0;
    uint64_t dip = 0;
    uint64_t clear = 0;
};

class DummyResource : public IUnknown {
  public:
    std::atomic<ULONG> refs{1};
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID, void **p) override {
        if (p)
            *p = nullptr;
        return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return ++refs; }
    ULONG STDMETHODCALLTYPE Release() override {
        ULONG n = --refs;
        if (!n)
            delete this;
        return n;
    }
    virtual ~DummyResource() = default;
};

class TrackedResource final : public DummyResource {
  public:
    int *destroyedCount = nullptr;
    explicit TrackedResource(int *dc) : destroyedCount(dc) {}
    ~TrackedResource() override {
        if (destroyedCount)
            ++(*destroyedCount);
    }
};

class MockDevice;

struct MockBlockRecord {
    bool isCustom = false;
    D3DSTATEBLOCKTYPE type = D3DSBT_ALL;
    std::array<bool, kMaxRenderStates> rsMask{};
    std::array<std::array<bool, kMaxSamplerStates>, kMaxSamplers> sampMask{};
    std::array<bool, kMaxSamplers> texMask{};
    bool vsMask = false;
    bool psMask = false;
    bool viewportMask = false;
    std::array<bool, kMaxVsConstF> vsConstFMask{};
    MockState saved{};
};

class MockStateBlock final : public IDirect3DStateBlock9 {
  public:
    MockDevice *dev;
    MockBlockRecord rec;
    std::atomic<ULONG> refs{1};

    MockStateBlock(MockDevice *d, MockBlockRecord r) : dev(d), rec(r) {}

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void **ppv) override {
        if (!ppv)
            return E_POINTER;
        *ppv = nullptr;
        if (IsEqualIID(riid, IID_IUnknown) || IsEqualIID(riid, IID_IDirect3DStateBlock9)) {
            *ppv = this;
            AddRef();
            return S_OK;
        }
        return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return ++refs; }
    ULONG STDMETHODCALLTYPE Release() override {
        ULONG n = --refs;
        if (!n)
            delete this;
        return n;
    }
    HRESULT STDMETHODCALLTYPE GetDevice(IDirect3DDevice9 **ppDevice) override;
    HRESULT STDMETHODCALLTYPE Capture() override;
    HRESULT STDMETHODCALLTYPE Apply() override;
};

class MockDevice final : public IDirect3DDevice9 {
  public:
    MockState state;
    MockCounters counts;
    bool recording = false;
    bool trackComRefs = false;
    MockBlockRecord recBuf;
    std::atomic<ULONG> refs{1};

    ~MockDevice() { releaseAllComRefs(); }

    template <typename T> void assignCom(T *&slot, T *val) {
        if (trackComRefs) {
            if (val)
                reinterpret_cast<IUnknown *>(val)->AddRef();
            if (slot)
                reinterpret_cast<IUnknown *>(slot)->Release();
        }
        slot = val;
    }

    void releaseAllComRefs() {
        if (!trackComRefs)
            return;
        for (auto &t : state.tex)
            assignCom(t, static_cast<IDirect3DBaseTexture9 *>(nullptr));
        assignCom(state.vs, static_cast<IDirect3DVertexShader9 *>(nullptr));
        assignCom(state.ps, static_cast<IDirect3DPixelShader9 *>(nullptr));
        assignCom(state.decl, static_cast<IDirect3DVertexDeclaration9 *>(nullptr));
        assignCom(state.indices, static_cast<IDirect3DIndexBuffer9 *>(nullptr));
        for (auto &st : state.streams)
            assignCom(st.vb, static_cast<IDirect3DVertexBuffer9 *>(nullptr));
    }

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void **ppv) override {
        if (!ppv)
            return E_POINTER;
        *ppv = nullptr;
        if (IsEqualIID(riid, IID_IUnknown) || IsEqualIID(riid, IID_IDirect3DDevice9)) {
            *ppv = this;
            AddRef();
            return S_OK;
        }
        return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return ++refs; }
    ULONG STDMETHODCALLTYPE Release() override {
        ULONG n = --refs;
        if (!n)
            delete this;
        return n;
    }

    HRESULT STDMETHODCALLTYPE TestCooperativeLevel() override { return D3D_OK; }
    UINT STDMETHODCALLTYPE GetAvailableTextureMem() override { return 0; }
    HRESULT STDMETHODCALLTYPE EvictManagedResources() override { return D3D_OK; }
    HRESULT STDMETHODCALLTYPE GetDirect3D(IDirect3D9 **) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE GetDeviceCaps(D3DCAPS9 *) override { return D3D_OK; }
    HRESULT STDMETHODCALLTYPE GetDisplayMode(UINT, D3DDISPLAYMODE *) override { return D3D_OK; }
    HRESULT STDMETHODCALLTYPE GetCreationParameters(D3DDEVICE_CREATION_PARAMETERS *) override { return D3D_OK; }
    HRESULT STDMETHODCALLTYPE SetCursorProperties(UINT, UINT, IDirect3DSurface9 *) override { return D3D_OK; }
    void STDMETHODCALLTYPE SetCursorPosition(int, int, DWORD) override {}
    WINBOOL STDMETHODCALLTYPE ShowCursor(WINBOOL) override { return TRUE; }
    HRESULT STDMETHODCALLTYPE CreateAdditionalSwapChain(D3DPRESENT_PARAMETERS *, IDirect3DSwapChain9 **) override {
        return E_NOTIMPL;
    }
    HRESULT STDMETHODCALLTYPE GetSwapChain(UINT, IDirect3DSwapChain9 **) override { return E_NOTIMPL; }
    UINT STDMETHODCALLTYPE GetNumberOfSwapChains() override { return 1; }
    HRESULT STDMETHODCALLTYPE Reset(D3DPRESENT_PARAMETERS *) override {
        counts.resets++;
        releaseAllComRefs();
        state = MockState{};
        recording = false;
        return D3D_OK;
    }
    HRESULT STDMETHODCALLTYPE Present(const RECT *, const RECT *, HWND, const RGNDATA *) override { return D3D_OK; }
    HRESULT STDMETHODCALLTYPE GetBackBuffer(UINT, UINT, D3DBACKBUFFER_TYPE, IDirect3DSurface9 **) override {
        return E_NOTIMPL;
    }
    HRESULT STDMETHODCALLTYPE GetRasterStatus(UINT, D3DRASTER_STATUS *) override { return D3D_OK; }
    HRESULT STDMETHODCALLTYPE SetDialogBoxMode(WINBOOL) override { return D3D_OK; }
    void STDMETHODCALLTYPE SetGammaRamp(UINT, DWORD, const D3DGAMMARAMP *) override {}
    void STDMETHODCALLTYPE GetGammaRamp(UINT, D3DGAMMARAMP *) override {}
    HRESULT STDMETHODCALLTYPE CreateTexture(UINT, UINT, UINT, DWORD, D3DFORMAT, D3DPOOL, IDirect3DTexture9 **,
                                            HANDLE *) override {
        return E_NOTIMPL;
    }
    HRESULT STDMETHODCALLTYPE CreateVolumeTexture(UINT, UINT, UINT, UINT, DWORD, D3DFORMAT, D3DPOOL,
                                                  IDirect3DVolumeTexture9 **, HANDLE *) override {
        return E_NOTIMPL;
    }
    HRESULT STDMETHODCALLTYPE CreateCubeTexture(UINT, UINT, DWORD, D3DFORMAT, D3DPOOL, IDirect3DCubeTexture9 **,
                                                HANDLE *) override {
        return E_NOTIMPL;
    }
    HRESULT STDMETHODCALLTYPE CreateVertexBuffer(UINT, DWORD, DWORD, D3DPOOL, IDirect3DVertexBuffer9 **,
                                                 HANDLE *) override {
        return E_NOTIMPL;
    }
    HRESULT STDMETHODCALLTYPE CreateIndexBuffer(UINT, DWORD, D3DFORMAT, D3DPOOL, IDirect3DIndexBuffer9 **,
                                                HANDLE *) override {
        return E_NOTIMPL;
    }
    HRESULT STDMETHODCALLTYPE CreateRenderTarget(UINT, UINT, D3DFORMAT, D3DMULTISAMPLE_TYPE, DWORD, WINBOOL,
                                                 IDirect3DSurface9 **, HANDLE *) override {
        return E_NOTIMPL;
    }
    HRESULT STDMETHODCALLTYPE CreateDepthStencilSurface(UINT, UINT, D3DFORMAT, D3DMULTISAMPLE_TYPE, DWORD, WINBOOL,
                                                        IDirect3DSurface9 **, HANDLE *) override {
        return E_NOTIMPL;
    }
    HRESULT STDMETHODCALLTYPE UpdateSurface(IDirect3DSurface9 *, const RECT *, IDirect3DSurface9 *,
                                            const POINT *) override {
        return D3D_OK;
    }
    HRESULT STDMETHODCALLTYPE UpdateTexture(IDirect3DBaseTexture9 *, IDirect3DBaseTexture9 *) override {
        return D3D_OK;
    }
    HRESULT STDMETHODCALLTYPE GetRenderTargetData(IDirect3DSurface9 *, IDirect3DSurface9 *) override { return D3D_OK; }
    HRESULT STDMETHODCALLTYPE GetFrontBufferData(UINT, IDirect3DSurface9 *) override { return D3D_OK; }
    HRESULT STDMETHODCALLTYPE StretchRect(IDirect3DSurface9 *, const RECT *, IDirect3DSurface9 *, const RECT *,
                                          D3DTEXTUREFILTERTYPE) override {
        return D3D_OK;
    }
    HRESULT STDMETHODCALLTYPE ColorFill(IDirect3DSurface9 *, const RECT *, D3DCOLOR) override { return D3D_OK; }
    HRESULT STDMETHODCALLTYPE CreateOffscreenPlainSurface(UINT, UINT, D3DFORMAT, D3DPOOL, IDirect3DSurface9 **,
                                                          HANDLE *) override {
        return E_NOTIMPL;
    }
    HRESULT STDMETHODCALLTYPE SetRenderTarget(DWORD, IDirect3DSurface9 *) override { return D3D_OK; }
    HRESULT STDMETHODCALLTYPE GetRenderTarget(DWORD, IDirect3DSurface9 **) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE SetDepthStencilSurface(IDirect3DSurface9 *) override { return D3D_OK; }
    HRESULT STDMETHODCALLTYPE GetDepthStencilSurface(IDirect3DSurface9 **) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE BeginScene() override { return D3D_OK; }
    HRESULT STDMETHODCALLTYPE EndScene() override { return D3D_OK; }
    HRESULT STDMETHODCALLTYPE Clear(DWORD, const D3DRECT *, DWORD, D3DCOLOR, float, DWORD) override {
        counts.clear++;
        return D3D_OK;
    }
    HRESULT STDMETHODCALLTYPE SetTransform(D3DTRANSFORMSTATETYPE, const D3DMATRIX *) override { return D3D_OK; }
    HRESULT STDMETHODCALLTYPE GetTransform(D3DTRANSFORMSTATETYPE, D3DMATRIX *) override { return D3D_OK; }
    HRESULT STDMETHODCALLTYPE MultiplyTransform(D3DTRANSFORMSTATETYPE, const D3DMATRIX *) override { return D3D_OK; }
    HRESULT STDMETHODCALLTYPE SetViewport(const D3DVIEWPORT9 *vp) override {
        if (vp) {
            if (recording) {
                recBuf.viewportMask = true;
                recBuf.saved.viewport = *vp;
            } else {
                state.viewport = *vp;
            }
        }
        return D3D_OK;
    }
    HRESULT STDMETHODCALLTYPE GetViewport(D3DVIEWPORT9 *vp) override {
        if (vp)
            *vp = state.viewport;
        return D3D_OK;
    }
    HRESULT STDMETHODCALLTYPE SetMaterial(const D3DMATERIAL9 *) override { return D3D_OK; }
    HRESULT STDMETHODCALLTYPE GetMaterial(D3DMATERIAL9 *) override { return D3D_OK; }
    HRESULT STDMETHODCALLTYPE SetLight(DWORD, const D3DLIGHT9 *) override { return D3D_OK; }
    HRESULT STDMETHODCALLTYPE GetLight(DWORD, D3DLIGHT9 *) override { return D3D_OK; }
    HRESULT STDMETHODCALLTYPE LightEnable(DWORD, WINBOOL) override { return D3D_OK; }
    HRESULT STDMETHODCALLTYPE GetLightEnable(DWORD, WINBOOL *) override { return D3D_OK; }
    HRESULT STDMETHODCALLTYPE SetClipPlane(DWORD, const float *) override { return D3D_OK; }
    HRESULT STDMETHODCALLTYPE GetClipPlane(DWORD, float *) override { return D3D_OK; }

    HRESULT STDMETHODCALLTYPE SetRenderState(D3DRENDERSTATETYPE s, DWORD v) override {
        counts.setRS++;
        UINT idx = static_cast<UINT>(s);
        if (idx < kMaxRenderStates) {
            if (recording) {
                recBuf.rsMask[idx] = true;
                recBuf.saved.rs[idx] = v;
            } else {
                state.rs[idx] = v;
            }
        }
        return D3D_OK;
    }
    HRESULT STDMETHODCALLTYPE GetRenderState(D3DRENDERSTATETYPE s, DWORD *v) override {
        UINT idx = static_cast<UINT>(s);
        if (v && idx < kMaxRenderStates)
            *v = state.rs[idx];
        return D3D_OK;
    }
    HRESULT STDMETHODCALLTYPE CreateStateBlock(D3DSTATEBLOCKTYPE type, IDirect3DStateBlock9 **ppSB) override {
        if (!ppSB)
            return D3DERR_INVALIDCALL;
        MockBlockRecord r;
        r.isCustom = false;
        r.type = type;
        r.saved = state;
        *ppSB = new MockStateBlock(this, r);
        return D3D_OK;
    }
    HRESULT STDMETHODCALLTYPE BeginStateBlock() override {
        recording = true;
        recBuf = MockBlockRecord{};
        recBuf.isCustom = true;
        return D3D_OK;
    }
    HRESULT STDMETHODCALLTYPE EndStateBlock(IDirect3DStateBlock9 **ppSB) override {
        if (!ppSB)
            return D3DERR_INVALIDCALL;
        recording = false;
        *ppSB = new MockStateBlock(this, recBuf);
        return D3D_OK;
    }
    HRESULT STDMETHODCALLTYPE SetClipStatus(const D3DCLIPSTATUS9 *) override { return D3D_OK; }
    HRESULT STDMETHODCALLTYPE GetClipStatus(D3DCLIPSTATUS9 *) override { return D3D_OK; }
    HRESULT STDMETHODCALLTYPE GetTexture(DWORD stage, IDirect3DBaseTexture9 **ppTex) override {
        int s = mapSamplerIndex(stage);
        if (ppTex && s >= 0)
            *ppTex = state.tex[s];
        return D3D_OK;
    }
    HRESULT STDMETHODCALLTYPE SetTexture(DWORD stage, IDirect3DBaseTexture9 *pTex) override {
        counts.setTex++;
        int s = mapSamplerIndex(stage);
        if (s >= 0) {
            if (recording) {
                recBuf.texMask[s] = true;
                recBuf.saved.tex[s] = pTex;
            } else {
                assignCom(state.tex[s], pTex);
            }
        }
        return D3D_OK;
    }
    HRESULT STDMETHODCALLTYPE GetTextureStageState(DWORD stage, D3DTEXTURESTAGESTATETYPE type, DWORD *v) override {
        if (v && stage < kMaxTexStages && static_cast<UINT>(type) < kMaxTexStageStates)
            *v = state.tss[stage][type];
        return D3D_OK;
    }
    HRESULT STDMETHODCALLTYPE SetTextureStageState(DWORD stage, D3DTEXTURESTAGESTATETYPE type, DWORD v) override {
        counts.setTSS++;
        if (stage < kMaxTexStages && static_cast<UINT>(type) < kMaxTexStageStates && !recording)
            state.tss[stage][type] = v;
        return D3D_OK;
    }
    HRESULT STDMETHODCALLTYPE GetSamplerState(DWORD samp, D3DSAMPLERSTATETYPE type, DWORD *v) override {
        int s = mapSamplerIndex(samp);
        if (v && s >= 0 && static_cast<UINT>(type) < kMaxSamplerStates)
            *v = state.samp[s][type];
        return D3D_OK;
    }
    HRESULT STDMETHODCALLTYPE SetSamplerState(DWORD samp, D3DSAMPLERSTATETYPE type, DWORD v) override {
        counts.setSamp++;
        int s = mapSamplerIndex(samp);
        if (s >= 0 && static_cast<UINT>(type) < kMaxSamplerStates) {
            if (recording) {
                recBuf.sampMask[s][type] = true;
                recBuf.saved.samp[s][type] = v;
            } else {
                state.samp[s][type] = v;
            }
        }
        return D3D_OK;
    }
    HRESULT STDMETHODCALLTYPE ValidateDevice(DWORD *) override { return D3D_OK; }
    HRESULT STDMETHODCALLTYPE SetPaletteEntries(UINT, const PALETTEENTRY *) override { return D3D_OK; }
    HRESULT STDMETHODCALLTYPE GetPaletteEntries(UINT, PALETTEENTRY *) override { return D3D_OK; }
    HRESULT STDMETHODCALLTYPE SetCurrentTexturePalette(UINT) override { return D3D_OK; }
    HRESULT STDMETHODCALLTYPE GetCurrentTexturePalette(UINT *) override { return D3D_OK; }
    HRESULT STDMETHODCALLTYPE SetScissorRect(const RECT *) override { return D3D_OK; }
    HRESULT STDMETHODCALLTYPE GetScissorRect(RECT *) override { return D3D_OK; }
    HRESULT STDMETHODCALLTYPE SetSoftwareVertexProcessing(WINBOOL) override { return D3D_OK; }
    WINBOOL STDMETHODCALLTYPE GetSoftwareVertexProcessing() override { return FALSE; }
    HRESULT STDMETHODCALLTYPE SetNPatchMode(float) override { return D3D_OK; }
    float STDMETHODCALLTYPE GetNPatchMode() override { return 0.0f; }
    HRESULT STDMETHODCALLTYPE DrawPrimitive(D3DPRIMITIVETYPE, UINT, UINT) override { return D3D_OK; }
    HRESULT STDMETHODCALLTYPE DrawIndexedPrimitive(D3DPRIMITIVETYPE, INT, UINT, UINT, UINT, UINT) override {
        counts.dip++;
        return D3D_OK;
    }
    HRESULT STDMETHODCALLTYPE DrawPrimitiveUP(D3DPRIMITIVETYPE, UINT, const void *, UINT) override {
        assignCom(state.streams[0].vb, static_cast<IDirect3DVertexBuffer9 *>(nullptr));
        state.streams[0] = StreamBinding{};
        return D3D_OK;
    }
    HRESULT STDMETHODCALLTYPE DrawIndexedPrimitiveUP(D3DPRIMITIVETYPE, UINT, UINT, UINT, const void *, D3DFORMAT,
                                                     const void *, UINT) override {
        assignCom(state.streams[0].vb, static_cast<IDirect3DVertexBuffer9 *>(nullptr));
        state.streams[0] = StreamBinding{};
        assignCom(state.indices, static_cast<IDirect3DIndexBuffer9 *>(nullptr));
        return D3D_OK;
    }
    HRESULT STDMETHODCALLTYPE ProcessVertices(UINT, UINT, UINT, IDirect3DVertexBuffer9 *, IDirect3DVertexDeclaration9 *,
                                              DWORD) override {
        return D3D_OK;
    }
    HRESULT STDMETHODCALLTYPE CreateVertexDeclaration(const D3DVERTEXELEMENT9 *, IDirect3DVertexDeclaration9 **) override {
        return E_NOTIMPL;
    }
    HRESULT STDMETHODCALLTYPE SetVertexDeclaration(IDirect3DVertexDeclaration9 *d) override {
        counts.setDecl++;
        if (!recording) {
            assignCom(state.decl, d);
            state.fvf = 0;
        }
        return D3D_OK;
    }
    HRESULT STDMETHODCALLTYPE GetVertexDeclaration(IDirect3DVertexDeclaration9 **d) override {
        if (d)
            *d = state.decl;
        return D3D_OK;
    }
    HRESULT STDMETHODCALLTYPE SetFVF(DWORD f) override {
        counts.setFVF++;
        if (!recording) {
            state.fvf = f;
            assignCom(state.decl, static_cast<IDirect3DVertexDeclaration9 *>(nullptr));
        }
        return D3D_OK;
    }
    HRESULT STDMETHODCALLTYPE GetFVF(DWORD *f) override {
        if (f)
            *f = state.fvf;
        return D3D_OK;
    }
    HRESULT STDMETHODCALLTYPE CreateVertexShader(const DWORD *, IDirect3DVertexShader9 **) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE SetVertexShader(IDirect3DVertexShader9 *s) override {
        counts.setVS++;
        if (recording) {
            recBuf.vsMask = true;
            recBuf.saved.vs = s;
        } else {
            assignCom(state.vs, s);
        }
        return D3D_OK;
    }
    HRESULT STDMETHODCALLTYPE GetVertexShader(IDirect3DVertexShader9 **s) override {
        if (s)
            *s = state.vs;
        return D3D_OK;
    }
    HRESULT STDMETHODCALLTYPE SetVertexShaderConstantF(UINT start, const float *data, UINT count) override {
        counts.setVsConstF++;
        counts.setVsConstFRegs += count;
        counts.lastVsConstFStart = start;
        counts.lastVsConstFCount = count;
        if (data && start + count <= kMaxVsConstF) {
            if (recording) {
                for (UINT i = 0; i < count; ++i) {
                    recBuf.vsConstFMask[start + i] = true;
                    std::memcpy(&recBuf.saved.vsConstF[(start + i) * 4], &data[i * 4], 4 * sizeof(float));
                }
            } else {
                std::memcpy(&state.vsConstF[start * 4], data, count * 4 * sizeof(float));
            }
        }
        return D3D_OK;
    }
    HRESULT STDMETHODCALLTYPE GetVertexShaderConstantF(UINT start, float *data, UINT count) override {
        if (data && start + count <= kMaxVsConstF)
            std::memcpy(data, &state.vsConstF[start * 4], count * 4 * sizeof(float));
        return D3D_OK;
    }
    HRESULT STDMETHODCALLTYPE SetVertexShaderConstantI(UINT start, const int *data, UINT count) override {
        counts.setVsConstI++;
        if (data && !recording && start + count <= kMaxConstI)
            std::memcpy(&state.vsConstI[start * 4], data, count * 4 * sizeof(int));
        return D3D_OK;
    }
    HRESULT STDMETHODCALLTYPE GetVertexShaderConstantI(UINT, int *, UINT) override { return D3D_OK; }
    HRESULT STDMETHODCALLTYPE SetVertexShaderConstantB(UINT start, const WINBOOL *data, UINT count) override {
        counts.setVsConstB++;
        if (data && !recording && start + count <= kMaxConstB)
            std::memcpy(&state.vsConstB[start], data, count * sizeof(WINBOOL));
        return D3D_OK;
    }
    HRESULT STDMETHODCALLTYPE GetVertexShaderConstantB(UINT, WINBOOL *, UINT) override { return D3D_OK; }
    HRESULT STDMETHODCALLTYPE SetStreamSource(UINT stream, IDirect3DVertexBuffer9 *vb, UINT offset, UINT stride) override {
        counts.setStream++;
        if (!recording && stream < kMaxStreams) {
            assignCom(state.streams[stream].vb, vb);
            state.streams[stream].offset = offset;
            state.streams[stream].stride = stride;
        }
        return D3D_OK;
    }
    HRESULT STDMETHODCALLTYPE GetStreamSource(UINT, IDirect3DVertexBuffer9 **, UINT *, UINT *) override { return D3D_OK; }
    HRESULT STDMETHODCALLTYPE SetStreamSourceFreq(UINT, UINT) override { return D3D_OK; }
    HRESULT STDMETHODCALLTYPE GetStreamSourceFreq(UINT, UINT *) override { return D3D_OK; }
    HRESULT STDMETHODCALLTYPE SetIndices(IDirect3DIndexBuffer9 *ib) override {
        counts.setIndices++;
        if (!recording)
            assignCom(state.indices, ib);
        return D3D_OK;
    }
    HRESULT STDMETHODCALLTYPE GetIndices(IDirect3DIndexBuffer9 **ib) override {
        if (ib)
            *ib = state.indices;
        return D3D_OK;
    }
    HRESULT STDMETHODCALLTYPE CreatePixelShader(const DWORD *, IDirect3DPixelShader9 **) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE SetPixelShader(IDirect3DPixelShader9 *s) override {
        counts.setPS++;
        if (recording) {
            recBuf.psMask = true;
            recBuf.saved.ps = s;
        } else {
            assignCom(state.ps, s);
        }
        return D3D_OK;
    }
    HRESULT STDMETHODCALLTYPE GetPixelShader(IDirect3DPixelShader9 **s) override {
        if (s)
            *s = state.ps;
        return D3D_OK;
    }
    HRESULT STDMETHODCALLTYPE SetPixelShaderConstantF(UINT start, const float *data, UINT count) override {
        counts.setPsConstF++;
        counts.setPsConstFRegs += count;
        if (data && !recording && start + count <= kMaxPsConstF)
            std::memcpy(&state.psConstF[start * 4], data, count * 4 * sizeof(float));
        return D3D_OK;
    }
    HRESULT STDMETHODCALLTYPE GetPixelShaderConstantF(UINT, float *, UINT) override { return D3D_OK; }
    HRESULT STDMETHODCALLTYPE SetPixelShaderConstantI(UINT start, const int *data, UINT count) override {
        counts.setPsConstI++;
        if (data && !recording && start + count <= kMaxConstI)
            std::memcpy(&state.psConstI[start * 4], data, count * 4 * sizeof(int));
        return D3D_OK;
    }
    HRESULT STDMETHODCALLTYPE GetPixelShaderConstantI(UINT, int *, UINT) override { return D3D_OK; }
    HRESULT STDMETHODCALLTYPE SetPixelShaderConstantB(UINT start, const WINBOOL *data, UINT count) override {
        counts.setPsConstB++;
        if (data && !recording && start + count <= kMaxConstB)
            std::memcpy(&state.psConstB[start], data, count * sizeof(WINBOOL));
        return D3D_OK;
    }
    HRESULT STDMETHODCALLTYPE GetPixelShaderConstantB(UINT, WINBOOL *, UINT) override { return D3D_OK; }
    HRESULT STDMETHODCALLTYPE DrawRectPatch(UINT, const float *, const D3DRECTPATCH_INFO *) override { return D3D_OK; }
    HRESULT STDMETHODCALLTYPE DrawTriPatch(UINT, const float *, const D3DTRIPATCH_INFO *) override { return D3D_OK; }
    HRESULT STDMETHODCALLTYPE DeletePatch(UINT) override { return D3D_OK; }
    HRESULT STDMETHODCALLTYPE CreateQuery(D3DQUERYTYPE, IDirect3DQuery9 **) override { return E_NOTIMPL; }
};

HRESULT STDMETHODCALLTYPE MockStateBlock::GetDevice(IDirect3DDevice9 **ppDevice) {
    if (!ppDevice)
        return D3DERR_INVALIDCALL;
    dev->AddRef();
    *ppDevice = dev;
    return S_OK;
}

HRESULT STDMETHODCALLTYPE MockStateBlock::Capture() {
    dev->counts.sbCapture++;
    if (!rec.isCustom) {
        rec.saved = dev->state;
    } else {
        for (size_t i = 0; i < kMaxRenderStates; ++i)
            if (rec.rsMask[i])
                rec.saved.rs[i] = dev->state.rs[i];
        for (size_t s = 0; s < kMaxSamplers; ++s) {
            for (size_t t = 0; t < kMaxSamplerStates; ++t)
                if (rec.sampMask[s][t])
                    rec.saved.samp[s][t] = dev->state.samp[s][t];
            if (rec.texMask[s])
                rec.saved.tex[s] = dev->state.tex[s];
        }
        if (rec.vsMask)
            rec.saved.vs = dev->state.vs;
        if (rec.psMask)
            rec.saved.ps = dev->state.ps;
        if (rec.viewportMask)
            rec.saved.viewport = dev->state.viewport;
        for (size_t i = 0; i < kMaxVsConstF; ++i)
            if (rec.vsConstFMask[i])
                std::memcpy(&rec.saved.vsConstF[i * 4], &dev->state.vsConstF[i * 4], 4 * sizeof(float));
    }
    return D3D_OK;
}

HRESULT STDMETHODCALLTYPE MockStateBlock::Apply() {
    dev->counts.sbApply++;
    if (!rec.isCustom) {
        if (rec.type == D3DSBT_ALL) {
            dev->state = rec.saved;
        } else if (rec.type == D3DSBT_PIXELSTATE) {
            dev->state.rs = rec.saved.rs;
            for (size_t s = 0; s < 16; ++s) {
                dev->state.samp[s] = rec.saved.samp[s];
                dev->state.tex[s] = rec.saved.tex[s];
            }
            dev->state.ps = rec.saved.ps;
            dev->state.psConstF = rec.saved.psConstF;
        } else if (rec.type == D3DSBT_VERTEXSTATE) {
            dev->state.rs = rec.saved.rs;
            dev->state.vs = rec.saved.vs;
            dev->state.vsConstF = rec.saved.vsConstF;
        }
    } else {
        for (size_t i = 0; i < kMaxRenderStates; ++i)
            if (rec.rsMask[i])
                dev->state.rs[i] = rec.saved.rs[i];
        for (size_t s = 0; s < kMaxSamplers; ++s) {
            for (size_t t = 0; t < kMaxSamplerStates; ++t)
                if (rec.sampMask[s][t])
                    dev->state.samp[s][t] = rec.saved.samp[s][t];
            if (rec.texMask[s])
                dev->state.tex[s] = rec.saved.tex[s];
        }
        if (rec.vsMask)
            dev->state.vs = rec.saved.vs;
        if (rec.psMask)
            dev->state.ps = rec.saved.ps;
        if (rec.viewportMask)
            dev->state.viewport = rec.saved.viewport;
        for (size_t i = 0; i < kMaxVsConstF; ++i)
            if (rec.vsConstFMask[i])
                std::memcpy(&dev->state.vsConstF[i * 4], &rec.saved.vsConstF[i * 4], 4 * sizeof(float));
    }
    return D3D_OK;
}

void testD3D9StateFilter() {
    std::printf("[test] D3D9 State Filter & StateBlock (LazyFlush=0 compatibility) ...\n");
    Config cfg;
    cfg.enable = true;
    cfg.stateFilter = true;
    cfg.stateFilterConstants = true;
    cfg.stateBlockWrap = true;
    cfg.stateBlockDiffApply = true;
    cfg.lazyFlush = false;

    auto *mock = new MockDevice();
    auto *dev = new TurboDevice(mock, nullptr, cfg);

    auto *tex1 = reinterpret_cast<IDirect3DBaseTexture9 *>(new DummyResource());
    auto *tex2 = reinterpret_cast<IDirect3DBaseTexture9 *>(new DummyResource());
    auto *vs1 = reinterpret_cast<IDirect3DVertexShader9 *>(new DummyResource());
    auto *ps1 = reinterpret_cast<IDirect3DPixelShader9 *>(new DummyResource());
    auto *decl1 = reinterpret_cast<IDirect3DVertexDeclaration9 *>(new DummyResource());
    auto *vb1 = reinterpret_cast<IDirect3DVertexBuffer9 *>(new DummyResource());
    auto *ib1 = reinterpret_cast<IDirect3DIndexBuffer9 *>(new DummyResource());

    // 1. Redundant RS / Sampler / TSS / Texture / Shader / Stream / Indices filtering
    for (int i = 0; i < 10; ++i) {
        dev->SetRenderState(D3DRS_ZENABLE, TRUE);
        dev->SetSamplerState(0, D3DSAMP_MAGFILTER, D3DTEXF_LINEAR);
        dev->SetSamplerState(D3DVERTEXTEXTURESAMPLER0, D3DSAMP_ADDRESSU, D3DTADDRESS_CLAMP);
        dev->SetTextureStageState(0, D3DTSS_COLOROP, D3DTOP_MODULATE);
        dev->SetTexture(0, tex1);
        dev->SetVertexShader(vs1);
        dev->SetPixelShader(ps1);
        dev->SetIndices(ib1);
        dev->SetStreamSource(0, vb1, 0, 32);
    }
    CHECK(mock->counts.setRS == 1, "Redundant SetRenderState should be filtered");
    CHECK(mock->counts.setSamp == 2, "Redundant SetSamplerState (pixel + vertex) should be filtered");
    CHECK(mock->counts.setTSS == 1, "Redundant SetTextureStageState should be filtered");
    CHECK(mock->counts.setTex == 1, "Redundant SetTexture should be filtered");
    CHECK(mock->counts.setVS == 1, "Redundant SetVertexShader should be filtered");
    CHECK(mock->counts.setPS == 1, "Redundant SetPixelShader should be filtered");
    CHECK(mock->counts.setIndices == 1, "Redundant SetIndices should be filtered");
    CHECK(mock->counts.setStream == 1, "Redundant SetStreamSource should be filtered");

    // 2. SetFVF <-> SetVertexDeclaration mutual invalidation
    dev->SetFVF(D3DFVF_XYZ);
    dev->SetFVF(D3DFVF_XYZ);
    CHECK(mock->counts.setFVF == 1, "Redundant SetFVF should be filtered");
    dev->SetVertexDeclaration(decl1);
    dev->SetVertexDeclaration(decl1);
    CHECK(mock->counts.setDecl == 1, "Redundant SetVertexDeclaration should be filtered");
    dev->SetFVF(D3DFVF_XYZ);
    CHECK(mock->counts.setFVF == 2, "SetVertexDeclaration must invalidate FVF shadow");
    dev->SetVertexDeclaration(decl1);
    CHECK(mock->counts.setDecl == 2, "SetFVF must invalidate VertexDeclaration shadow");

    // 3. DrawPrimitiveUP / DrawIndexedPrimitiveUP invalidation
    dev->DrawPrimitiveUP(D3DPT_TRIANGLELIST, 1, nullptr, 16);
    dev->SetStreamSource(0, vb1, 0, 32);
    CHECK(mock->counts.setStream == 2, "DrawPrimitiveUP must invalidate Stream 0 shadow");
    dev->DrawIndexedPrimitiveUP(D3DPT_TRIANGLELIST, 0, 3, 1, nullptr, D3DFMT_INDEX16, nullptr, 16);
    dev->SetStreamSource(0, vb1, 0, 32);
    dev->SetIndices(ib1);
    CHECK(mock->counts.setStream == 3, "DrawIndexedPrimitiveUP must invalidate Stream 0 shadow");
    CHECK(mock->counts.setIndices == 2, "DrawIndexedPrimitiveUP must invalidate Indices shadow");

    // 4. ConstantF/I/B full filter & minimal dirty range trimming
    std::array<float, 16 * 4> cbuf{};
    for (size_t i = 0; i < cbuf.size(); ++i)
        cbuf[i] = static_cast<float>(i) * 0.5f;

    dev->SetVertexShaderConstantF(0, cbuf.data(), 16);
    dev->SetVertexShaderConstantF(0, cbuf.data(), 16);
    CHECK(mock->counts.setVsConstF == 1, "Identical ConstantF call should be completely filtered");
    CHECK(mock->counts.setVsConstFRegs == 16, "First ConstantF should forward 16 regs");

    // Modify only registers 5 and 8 -> minimal dirty range is [5..8] (start=5, count=4)
    cbuf[5 * 4 + 2] = 99.25f;
    cbuf[8 * 4 + 0] = -42.0f;
    dev->SetVertexShaderConstantF(0, cbuf.data(), 16);
    CHECK(mock->counts.setVsConstF == 2, "Dirty ConstantF should forward once");
    CHECK(mock->counts.lastVsConstFStart == 5 && mock->counts.lastVsConstFCount == 4,
          "ConstantF dirty range should trim to [5, count=4]");
    CHECK(std::memcmp(mock->state.vsConstF.data(), cbuf.data(), cbuf.size() * sizeof(float)) == 0,
          "Mock VS ConstantF buffer must match exactly");

    std::array<int, 4 * 4> ibuf{1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16};
    std::array<WINBOOL, 4> bbuf{TRUE, FALSE, TRUE, FALSE};
    dev->SetPixelShaderConstantI(0, ibuf.data(), 4);
    dev->SetPixelShaderConstantI(0, ibuf.data(), 4);
    dev->SetPixelShaderConstantB(0, bbuf.data(), 4);
    dev->SetPixelShaderConstantB(0, bbuf.data(), 4);
    CHECK(mock->counts.setPsConstI == 1, "Redundant ConstantI should be filtered");
    CHECK(mock->counts.setPsConstB == 1, "Redundant ConstantB should be filtered");

    // 5. Custom StateBlock diff-Apply + Capture/Apply consistency
    dev->SetRenderState(D3DRS_ALPHABLENDENABLE, FALSE);
    dev->SetTexture(0, tex1);
    const uint64_t rsBeforeRec = mock->counts.setRS;

    IDirect3DStateBlock9 *sbCustom = nullptr;
    CHECK(SUCCEEDED(dev->BeginStateBlock()), "BeginStateBlock");
    dev->SetRenderState(D3DRS_ALPHABLENDENABLE, TRUE);
    dev->SetTexture(0, tex2);
    CHECK(SUCCEEDED(dev->EndStateBlock(&sbCustom)) && sbCustom != nullptr, "EndStateBlock");
    CHECK(mock->counts.setRS == rsBeforeRec + 1, "Recording must forward to inner device");
    CHECK(mock->state.rs[D3DRS_ALPHABLENDENABLE] == FALSE, "Recording must not mutate live device state");

    // Apply custom block -> diff apply should emit RS and Texture changes without calling inner->Apply()
    const uint64_t sbApplyBefore = mock->counts.sbApply;
    CHECK(SUCCEEDED(sbCustom->Apply()), "Custom StateBlock diff Apply");
    CHECK(mock->counts.sbApply == sbApplyBefore, "Diff Apply should bypass inner->Apply()");
    CHECK(mock->state.rs[D3DRS_ALPHABLENDENABLE] == TRUE, "Diff Apply must update RS");
    CHECK(mock->state.tex[0] == tex2, "Diff Apply must update Texture");
    CHECK(dev->stats.stateBlockDiffApplies == 1, "stateBlockDiffApplies should increment");

    // Re-applying same custom block should emit zero inner calls
    const uint64_t rsAfterFirstApply = mock->counts.setRS;
    const uint64_t texAfterFirstApply = mock->counts.setTex;
    CHECK(SUCCEEDED(sbCustom->Apply()), "Redundant custom StateBlock Apply");
    CHECK(mock->counts.setRS == rsAfterFirstApply, "Redundant diff Apply should filter RS");
    CHECK(mock->counts.setTex == texAfterFirstApply, "Redundant diff Apply should filter Texture");

    // Capture current state (FALSE, tex1), mutate to (TRUE, tex2), then Apply -> must restore (FALSE, tex1)
    dev->SetRenderState(D3DRS_ALPHABLENDENABLE, FALSE);
    dev->SetTexture(0, tex1);
    CHECK(SUCCEEDED(sbCustom->Capture()), "Custom StateBlock Capture");
    dev->SetRenderState(D3DRS_ALPHABLENDENABLE, TRUE);
    dev->SetTexture(0, tex2);
    CHECK(SUCCEEDED(sbCustom->Apply()), "Apply after Capture");
    CHECK(mock->state.rs[D3DRS_ALPHABLENDENABLE] == FALSE, "Apply after Capture must restore RS");
    CHECK(mock->state.tex[0] == tex1, "Apply after Capture must restore Texture");
    sbCustom->Release();

    // 6. Custom StateBlock with untracked state (SetViewport) -> must fall back to full Apply + invalidate shadow
    IDirect3DStateBlock9 *sbUntracked = nullptr;
    D3DVIEWPORT9 vp1{0, 0, 640, 480, 0.0f, 1.0f};
    D3DVIEWPORT9 vp2{10, 20, 320, 240, 0.0f, 1.0f};
    dev->SetViewport(&vp1);
    CHECK(SUCCEEDED(dev->BeginStateBlock()), "BeginStateBlock untracked");
    dev->SetRenderState(D3DRS_CULLMODE, D3DCULL_NONE);
    dev->SetViewport(&vp2);
    CHECK(SUCCEEDED(dev->EndStateBlock(&sbUntracked)) && sbUntracked != nullptr, "EndStateBlock untracked");

    dev->SetRenderState(D3DRS_CULLMODE, D3DCULL_CCW);
    const uint64_t fullBefore = dev->stats.stateBlockFullApplies;
    CHECK(SUCCEEDED(sbUntracked->Apply()), "Untracked StateBlock Apply");
    CHECK(dev->stats.stateBlockFullApplies == fullBefore + 1, "Untracked block must use full Apply");
    CHECK(mock->state.rs[D3DRS_CULLMODE] == D3DCULL_NONE, "Full Apply must set RS");
    CHECK(mock->state.viewport.Width == 320, "Full Apply must set Viewport");

    // Shadow for D3DRS_CULLMODE was invalidated, so setting D3DCULL_NONE again must forward once
    const uint64_t rsBeforeReemit = mock->counts.setRS;
    dev->SetRenderState(D3DRS_CULLMODE, D3DCULL_NONE);
    CHECK(mock->counts.setRS == rsBeforeReemit + 1, "Full Apply must invalidate affected RS shadow");
    sbUntracked->Release();

    // 7. CreateStateBlock(D3DSBT_ALL) -> Apply must invalidate all shadows
    dev->SetRenderState(D3DRS_ZENABLE, FALSE);
    IDirect3DStateBlock9 *sbAll = nullptr;
    CHECK(SUCCEEDED(dev->CreateStateBlock(D3DSBT_ALL, &sbAll)) && sbAll != nullptr, "CreateStateBlock(ALL)");
    dev->SetRenderState(D3DRS_ZENABLE, TRUE);
    CHECK(SUCCEEDED(sbAll->Apply()), "CreateStateBlock(ALL) Apply");
    CHECK(mock->state.rs[D3DRS_ZENABLE] == FALSE, "ALL StateBlock Apply must restore ZENABLE");
    const uint64_t rsAfterAll = mock->counts.setRS;
    dev->SetRenderState(D3DRS_ZENABLE, FALSE);
    CHECK(mock->counts.setRS == rsAfterAll + 1, "ALL StateBlock Apply must invalidate shadow");
    sbAll->Release();

    // 8. Reset() must invalidate all shadows
    dev->SetRenderState(D3DRS_ZENABLE, TRUE);
    dev->SetVertexShaderConstantF(0, cbuf.data(), 4);
    const uint64_t rsBeforeReset = mock->counts.setRS;
    const uint64_t vsConstBeforeReset = mock->counts.setVsConstF;
    CHECK(SUCCEEDED(dev->Reset(nullptr)), "Reset()");
    dev->SetRenderState(D3DRS_ZENABLE, TRUE);
    dev->SetVertexShaderConstantF(0, cbuf.data(), 4);
    CHECK(mock->counts.setRS == rsBeforeReset + 1, "Reset must invalidate RS shadow");
    CHECK(mock->counts.setVsConstF == vsConstBeforeReset + 1, "Reset must invalidate ConstantF shadow");

    std::printf("  [ok] StateFilter stats: state=%llu/%llu filtered, constRegs=%llu/%llu saved, sbDiff=%llu, sbFull=%llu\n",
                static_cast<unsigned long long>(dev->stats.filteredStateCalls),
                static_cast<unsigned long long>(dev->stats.totalStateCalls),
                static_cast<unsigned long long>(dev->stats.savedConstRegs),
                static_cast<unsigned long long>(dev->stats.totalConstRegs),
                static_cast<unsigned long long>(dev->stats.stateBlockDiffApplies),
                static_cast<unsigned long long>(dev->stats.stateBlockFullApplies));

    dev->Release();
    reinterpret_cast<DummyResource *>(tex1)->Release();
    reinterpret_cast<DummyResource *>(tex2)->Release();
    reinterpret_cast<DummyResource *>(vs1)->Release();
    reinterpret_cast<DummyResource *>(ps1)->Release();
    reinterpret_cast<DummyResource *>(decl1)->Release();
    reinterpret_cast<DummyResource *>(vb1)->Release();
    reinterpret_cast<DummyResource *>(ib1)->Release();
}

void testLazyStateFlush() {
    std::printf("[test] True Lazy State Flush (Cancellation, Ordering, Get/Clear/SB, COM Refcount, Bench) ...\n");
    Config cfg;
    cfg.enable = true;
    cfg.stateFilter = true;
    cfg.stateFilterConstants = true;
    cfg.stateBlockWrap = true;
    cfg.stateBlockDiffApply = true;
    cfg.lazyFlush = true;

    auto *mock = new MockDevice();
    auto *dev = new TurboDevice(mock, nullptr, cfg);

    auto *tex1 = reinterpret_cast<IDirect3DBaseTexture9 *>(new DummyResource());
    auto *tex2 = reinterpret_cast<IDirect3DBaseTexture9 *>(new DummyResource());
    auto *vs1 = reinterpret_cast<IDirect3DVertexShader9 *>(new DummyResource());
    auto *ps1 = reinterpret_cast<IDirect3DPixelShader9 *>(new DummyResource());
    auto *decl1 = reinterpret_cast<IDirect3DVertexDeclaration9 *>(new DummyResource());
    auto *vb1 = reinterpret_cast<IDirect3DVertexBuffer9 *>(new DummyResource());
    auto *ib1 = reinterpret_cast<IDirect3DIndexBuffer9 *>(new DummyResource());

    // 1. Cancellation test: A -> B -> A before Draw must emit zero inner calls and increment cancel counters
    const float c0A[4] = {1.0f, 2.0f, 3.0f, 4.0f};
    const float c0B[4] = {9.0f, 8.0f, 7.0f, 6.0f};
    dev->SetRenderState(D3DRS_ZENABLE, TRUE);
    dev->SetVertexShaderConstantF(0, c0A, 1);
    dev->DrawIndexedPrimitive(D3DPT_TRIANGLELIST, 0, 0, 3, 0, 1);

    const uint64_t rsBeforeCancel = mock->counts.setRS;
    const uint64_t vsConstBeforeCancel = mock->counts.setVsConstF;
    const uint64_t cancelStatesBefore = dev->stats.lazyCancelledStates;
    const uint64_t cancelConstsBefore = dev->stats.lazyCancelledConsts;

    dev->SetRenderState(D3DRS_ZENABLE, FALSE);
    dev->SetRenderState(D3DRS_ZENABLE, TRUE);
    dev->SetVertexShaderConstantF(0, c0B, 1);
    dev->SetVertexShaderConstantF(0, c0A, 1);
    dev->DrawIndexedPrimitive(D3DPT_TRIANGLELIST, 0, 0, 3, 0, 1);

    CHECK(mock->counts.setRS == rsBeforeCancel, "Cancelled RenderState must emit zero inner SetRenderState calls");
    CHECK(dev->stats.lazyCancelledStates > cancelStatesBefore, "lazyCancelledStates must increment on cancellation");
    CHECK(mock->counts.setVsConstF == vsConstBeforeCancel,
          "Cancelled VS ConstantF must emit zero inner SetVertexShaderConstantF calls");
    CHECK(dev->stats.lazyCancelledConsts > cancelConstsBefore, "lazyCancelledConsts must increment on cancellation");

    // 2. Deferred flush & ordering test (including SetFVF/SetVertexDeclaration mutual exclusion & disjoint dirty consts)
    std::array<float, 16 * 4> vsBuf{};
    std::array<float, 16 * 4> psBuf{};
    for (size_t i = 0; i < vsBuf.size(); ++i) {
        vsBuf[i] = static_cast<float>(i) * 0.25f;
        psBuf[i] = static_cast<float>(i) * 0.5f;
    }
    dev->SetVertexShaderConstantF(0, vsBuf.data(), 16);
    dev->SetPixelShaderConstantF(0, psBuf.data(), 16);
    dev->DrawIndexedPrimitive(D3DPT_TRIANGLELIST, 0, 0, 3, 0, 1);

    const MockCounters snap = mock->counts;
    dev->SetRenderState(D3DRS_CULLMODE, D3DCULL_NONE);
    dev->SetSamplerState(0, D3DSAMP_MAGFILTER, D3DTEXF_POINT);
    dev->SetTexture(0, tex1);
    dev->SetVertexShader(vs1);
    dev->SetPixelShader(ps1);
    dev->SetFVF(D3DFVF_XYZ);
    dev->SetVertexDeclaration(decl1);
    dev->SetIndices(ib1);
    dev->SetStreamSource(0, vb1, 16, 32);

    // Dirty only regs 0..1 and 10..11 while 2..9 stay clean
    vsBuf[0] = 100.0f;
    vsBuf[1 * 4 + 3] = 101.0f;
    vsBuf[10 * 4 + 0] = 110.0f;
    vsBuf[11 * 4 + 2] = 111.0f;
    psBuf[0] = 200.0f;
    psBuf[1 * 4 + 1] = 201.0f;
    psBuf[10 * 4 + 2] = 210.0f;
    psBuf[11 * 4 + 3] = 211.0f;
    dev->SetVertexShaderConstantF(0, vsBuf.data(), 16);
    dev->SetPixelShaderConstantF(0, psBuf.data(), 16);

    // Nothing should have reached inner before DrawIndexedPrimitive
    CHECK(mock->counts.setRS == snap.setRS, "SetRenderState must be deferred until Draw");
    CHECK(mock->counts.setSamp == snap.setSamp, "SetSamplerState must be deferred until Draw");
    CHECK(mock->counts.setTex == snap.setTex, "SetTexture must be deferred until Draw");
    CHECK(mock->counts.setVS == snap.setVS, "SetVertexShader must be deferred until Draw");
    CHECK(mock->counts.setPS == snap.setPS, "SetPixelShader must be deferred until Draw");
    CHECK(mock->counts.setFVF == snap.setFVF, "SetFVF must be deferred until Draw");
    CHECK(mock->counts.setDecl == snap.setDecl, "SetVertexDeclaration must be deferred until Draw");
    CHECK(mock->counts.setIndices == snap.setIndices, "SetIndices must be deferred until Draw");
    CHECK(mock->counts.setStream == snap.setStream, "SetStreamSource must be deferred until Draw");
    CHECK(mock->counts.setVsConstF == snap.setVsConstF, "SetVertexShaderConstantF must be deferred until Draw");
    CHECK(mock->counts.setPsConstF == snap.setPsConstF, "SetPixelShaderConstantF must be deferred until Draw");

    dev->DrawIndexedPrimitive(D3DPT_TRIANGLELIST, 0, 0, 3, 0, 1);

    CHECK(mock->state.rs[D3DRS_CULLMODE] == D3DCULL_NONE, "Deferred RS must flush on Draw");
    CHECK(mock->state.samp[0][D3DSAMP_MAGFILTER] == D3DTEXF_POINT, "Deferred Sampler must flush on Draw");
    CHECK(mock->state.tex[0] == tex1, "Deferred Texture must flush on Draw");
    CHECK(mock->state.vs == vs1, "Deferred VS must flush on Draw");
    CHECK(mock->state.ps == ps1, "Deferred PS must flush on Draw");
    CHECK(mock->state.decl == decl1, "Deferred VertexDeclaration must flush on Draw");
    CHECK(mock->counts.setFVF == snap.setFVF, "Superseded SetFVF before SetVertexDeclaration must not flush");
    CHECK(mock->state.indices == ib1, "Deferred Indices must flush on Draw");
    CHECK(mock->state.streams[0].vb == vb1 && mock->state.streams[0].offset == 16 &&
              mock->state.streams[0].stride == 32,
          "Deferred StreamSource must flush on Draw");
    CHECK(std::memcmp(mock->state.vsConstF.data(), vsBuf.data(), vsBuf.size() * sizeof(float)) == 0,
          "Deferred VS ConstantF values must match exactly on Draw");
    CHECK(std::memcmp(mock->state.psConstF.data(), psBuf.data(), psBuf.size() * sizeof(float)) == 0,
          "Deferred PS ConstantF values must match exactly on Draw");
    CHECK(mock->counts.setVsConstFRegs == snap.setVsConstFRegs + 4,
          "Disjoint dirty VS ConstantF ranges [0..1] and [10..11] should upload only 4 regs");
    CHECK(mock->counts.setPsConstFRegs == snap.setPsConstFRegs + 4,
          "Disjoint dirty PS ConstantF ranges [0..1] and [10..11] should upload only 4 regs");
    CHECK(dev->stats.lazyFlushCalls > 0 && dev->stats.lazyFlushedStates > 0 && dev->stats.lazyFlushedConsts > 0,
          "Lazy flush counters must be populated");

    // 3. Get* (shadow read without flush) / Clear / CreateStateBlock consistency test
    const uint64_t flushCallsBeforeGet = dev->stats.lazyFlushCalls;
    dev->SetRenderState(D3DRS_ALPHATESTENABLE, TRUE);
    DWORD gotRS = FALSE;
    CHECK(SUCCEEDED(dev->GetRenderState(D3DRS_ALPHATESTENABLE, &gotRS)) && gotRS == TRUE,
          "GetRenderState must return pending desired RS");
    CHECK(dev->stats.lazyFlushCalls == flushCallsBeforeGet,
          "GetRenderState must serve from desired/shadow without flushing");
    CHECK(dev->stats.shadowGetHits > 0, "GetRenderState must increment shadowGetHits");

    dev->SetTexture(1, tex2);
    IDirect3DBaseTexture9 *gotTex = nullptr;
    CHECK(SUCCEEDED(dev->GetTexture(1, &gotTex)) && gotTex == tex2,
          "GetTexture must return pending desired Texture");
    CHECK(dev->stats.lazyFlushCalls == flushCallsBeforeGet,
          "GetTexture must serve from desired/shadow without flushing");
    if (gotTex)
        gotTex->Release();

    dev->SetRenderState(D3DRS_ZWRITEENABLE, FALSE);
    CHECK(SUCCEEDED(dev->Clear(0, nullptr, D3DCLEAR_TARGET, 0, 1.0f, 0)), "Clear");
    CHECK(mock->state.rs[D3DRS_ALPHATESTENABLE] == TRUE && mock->state.tex[1] == tex2 &&
              mock->state.rs[D3DRS_ZWRITEENABLE] == FALSE,
          "Clear must flush pending state");

    dev->SetRenderState(D3DRS_SCISSORTESTENABLE, TRUE);
    IDirect3DStateBlock9 *sb = nullptr;
    CHECK(SUCCEEDED(dev->CreateStateBlock(D3DSBT_ALL, &sb)) && sb != nullptr, "CreateStateBlock(ALL) lazy");
    CHECK(mock->state.rs[D3DRS_SCISSORTESTENABLE] == TRUE, "CreateStateBlock must flush pending state first");
    dev->SetRenderState(D3DRS_SCISSORTESTENABLE, FALSE);
    dev->DrawIndexedPrimitive(D3DPT_TRIANGLELIST, 0, 0, 3, 0, 1);
    CHECK(mock->state.rs[D3DRS_SCISSORTESTENABLE] == FALSE, "Mutated RS flushed");
    CHECK(SUCCEEDED(sb->Apply()), "StateBlock Apply after lazy flush");
    CHECK(mock->state.rs[D3DRS_SCISSORTESTENABLE] == TRUE, "StateBlock Apply must restore flushed state");
    sb->Release();

    dev->Release();
    reinterpret_cast<DummyResource *>(tex1)->Release();
    reinterpret_cast<DummyResource *>(tex2)->Release();
    reinterpret_cast<DummyResource *>(vs1)->Release();
    reinterpret_cast<DummyResource *>(ps1)->Release();
    reinterpret_cast<DummyResource *>(decl1)->Release();
    reinterpret_cast<DummyResource *>(vb1)->Release();
    reinterpret_cast<DummyResource *>(ib1)->Release();

    // 4. COM Refcount Safety test (deferred SetTexture / SetVertexShader / SetStreamSource + Reset)
    {
        auto *mockRef = new MockDevice();
        mockRef->trackComRefs = true;
        auto *devRef = new TurboDevice(mockRef, nullptr, cfg);

        int texDestroyed = 0, vsDestroyed = 0, vbDestroyed = 0;
        auto *rawTex = new TrackedResource(&texDestroyed);
        auto *rawVs = new TrackedResource(&vsDestroyed);
        auto *rawVb = new TrackedResource(&vbDestroyed);
        auto *tTex = reinterpret_cast<IDirect3DBaseTexture9 *>(rawTex);
        auto *tVs = reinterpret_cast<IDirect3DVertexShader9 *>(rawVs);
        auto *tVb = reinterpret_cast<IDirect3DVertexBuffer9 *>(rawVb);

        devRef->SetTexture(0, tTex);
        devRef->SetVertexShader(tVs);
        devRef->SetStreamSource(0, tVb, 0, 32);

        // Drop caller references BEFORE DrawIndexedPrimitive
        rawTex->Release();
        rawVs->Release();
        rawVb->Release();

        CHECK(texDestroyed == 0 && rawTex->refs.load() >= 1, "Pending texture must stay alive before Draw");
        CHECK(vsDestroyed == 0 && rawVs->refs.load() >= 1, "Pending VS must stay alive before Draw");
        CHECK(vbDestroyed == 0 && rawVb->refs.load() >= 1, "Pending VB must stay alive before Draw");

        devRef->DrawIndexedPrimitive(D3DPT_TRIANGLELIST, 0, 0, 3, 0, 1);
        CHECK(mockRef->state.tex[0] == tTex && texDestroyed == 0, "Texture must be bound and alive after Draw");
        CHECK(mockRef->state.vs == tVs && vsDestroyed == 0, "VS must be bound and alive after Draw");
        CHECK(mockRef->state.streams[0].vb == tVb && vbDestroyed == 0, "VB must be bound and alive after Draw");

        // Unbind and Draw -> refcounts must return cleanly to 0 with zero leaks
        devRef->SetTexture(0, nullptr);
        devRef->SetVertexShader(nullptr);
        devRef->SetStreamSource(0, nullptr, 0, 0);
        devRef->DrawIndexedPrimitive(D3DPT_TRIANGLELIST, 0, 0, 3, 0, 1);
        CHECK(texDestroyed == 1, "Unbound texture must be released with zero leaks");
        CHECK(vsDestroyed == 1, "Unbound VS must be released with zero leaks");
        CHECK(vbDestroyed == 1, "Unbound VB must be released with zero leaks");

        // Reset() with pending COM refs must release all of them cleanly with zero leaks
        int tex2Destroyed = 0, vs2Destroyed = 0, vb2Destroyed = 0;
        auto *rawTex2 = new TrackedResource(&tex2Destroyed);
        auto *rawVs2 = new TrackedResource(&vs2Destroyed);
        auto *rawVb2 = new TrackedResource(&vb2Destroyed);
        devRef->SetTexture(0, reinterpret_cast<IDirect3DBaseTexture9 *>(rawTex2));
        devRef->SetVertexShader(reinterpret_cast<IDirect3DVertexShader9 *>(rawVs2));
        devRef->SetStreamSource(0, reinterpret_cast<IDirect3DVertexBuffer9 *>(rawVb2), 0, 32);
        rawTex2->Release();
        rawVs2->Release();
        rawVb2->Release();

        CHECK(tex2Destroyed == 0 && vs2Destroyed == 0 && vb2Destroyed == 0,
              "Pending resources must stay alive before Reset");
        CHECK(SUCCEEDED(devRef->Reset(nullptr)), "Reset() with pending COM refs");
        CHECK(tex2Destroyed == 1 && vs2Destroyed == 1 && vb2Destroyed == 1,
              "Reset() must release all pending COM refs with zero leaks");

        devRef->Release();
    }

    // 5. Micro-benchmark: MME-style EndPass restore + BeginPass overwrite + DrawIndexedPrimitive
    {
        auto *benchMock = new MockDevice();
        auto *benchDev = new TurboDevice(benchMock, nullptr, cfg);
        auto *bTexA = reinterpret_cast<IDirect3DBaseTexture9 *>(new DummyResource());
        auto *bTexB = reinterpret_cast<IDirect3DBaseTexture9 *>(new DummyResource());
        const float restoreC[16] = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0};
        float passC[16] = {1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16};

        // Prime initial committed state
        benchDev->SetRenderState(D3DRS_ALPHABLENDENABLE, TRUE);
        benchDev->SetRenderState(D3DRS_ZWRITEENABLE, TRUE);
        benchDev->SetRenderState(D3DRS_CULLMODE, D3DCULL_CCW);
        benchDev->SetSamplerState(0, D3DSAMP_MAGFILTER, D3DTEXF_LINEAR);
        benchDev->SetTexture(0, bTexA);
        benchDev->SetVertexShaderConstantF(0, passC, 4);
        benchDev->DrawIndexedPrimitive(D3DPT_TRIANGLELIST, 0, 0, 3, 0, 1);

        const uint64_t innerBefore =
            benchMock->counts.setRS + benchMock->counts.setSamp + benchMock->counts.setTex + benchMock->counts.setVsConstF;
        constexpr int kIters = 50000;
        const auto t0 = std::chrono::steady_clock::now();
        for (int i = 0; i < kIters; ++i) {
            // EndPass restore to defaults
            benchDev->SetRenderState(D3DRS_ALPHABLENDENABLE, FALSE);
            benchDev->SetRenderState(D3DRS_ZWRITEENABLE, FALSE);
            benchDev->SetRenderState(D3DRS_CULLMODE, D3DCULL_NONE);
            benchDev->SetSamplerState(0, D3DSAMP_MAGFILTER, D3DTEXF_POINT);
            benchDev->SetTexture(0, bTexB);
            benchDev->SetVertexShaderConstantF(0, restoreC, 4);

            // BeginPass overwrites back to pass state (cancelling 5/5 states and 3/4 constants)
            benchDev->SetRenderState(D3DRS_ALPHABLENDENABLE, TRUE);
            benchDev->SetRenderState(D3DRS_ZWRITEENABLE, TRUE);
            benchDev->SetRenderState(D3DRS_CULLMODE, D3DCULL_CCW);
            benchDev->SetSamplerState(0, D3DSAMP_MAGFILTER, D3DTEXF_LINEAR);
            benchDev->SetTexture(0, bTexA);
            passC[12] = static_cast<float>(i);
            benchDev->SetVertexShaderConstantF(0, passC, 4);

            benchDev->DrawIndexedPrimitive(D3DPT_TRIANGLELIST, 0, 0, 3, 0, 1);
        }
        const auto t1 = std::chrono::steady_clock::now();
        const double elapsedMs = std::chrono::duration<double, std::milli>(t1 - t0).count();
        const uint64_t innerAfter =
            benchMock->counts.setRS + benchMock->counts.setSamp + benchMock->counts.setTex + benchMock->counts.setVsConstF;

        CHECK(benchDev->stats.lazyCancelledStates >= static_cast<uint64_t>(kIters) * 5,
              "Micro-bench should cancel all 5 restored states per iteration");
        std::printf("  [bench] LazyFlush %d iters: %.2f ms, innerCalls=%llu, cancel(st/c)=%llu/%llu, "
                    "flush(st/c/calls)=%llu/%llu/%llu\n",
                    kIters, elapsedMs, static_cast<unsigned long long>(innerAfter - innerBefore),
                    static_cast<unsigned long long>(benchDev->stats.lazyCancelledStates),
                    static_cast<unsigned long long>(benchDev->stats.lazyCancelledConsts),
                    static_cast<unsigned long long>(benchDev->stats.lazyFlushedStates),
                    static_cast<unsigned long long>(benchDev->stats.lazyFlushedConsts),
                    static_cast<unsigned long long>(benchDev->stats.lazyFlushCalls));

        benchDev->Release();
        reinterpret_cast<DummyResource *>(bTexA)->Release();
        reinterpret_cast<DummyResource *>(bTexB)->Release();
    }
}

// Writes a valid 4-frame 32x32 animated GIF89a with transparent background (index 0) and distinct per-frame colors.
bool writeTestAnimatedGif(const std::filesystem::path &path) {
    constexpr uint16_t W = 32;
    constexpr uint16_t H = 32;
    std::vector<uint8_t> out;
    auto pushU16 = [&](uint16_t v) {
        out.push_back(static_cast<uint8_t>(v & 0xFF));
        out.push_back(static_cast<uint8_t>((v >> 8) & 0xFF));
    };

    // Header
    const char *hdr = "GIF89a";
    out.insert(out.end(), hdr, hdr + 6);

    // Logical Screen Descriptor: 32x32, GCT=1, 16 colors (size=3 => 2^(3+1)=16)
    pushU16(W);
    pushU16(H);
    out.push_back(0x83);
    out.push_back(0);
    out.push_back(0);

    // Global Color Table (16 RGB entries)
    const uint8_t palette[16][3] = {
        {0, 0, 0},       // 0: transparent
        {220, 40, 40},   // 1: red
        {40, 200, 60},   // 2: green
        {50, 100, 240},  // 3: blue
        {240, 210, 30},  // 4: yellow
        {230, 60, 220},  // 5: magenta
        {40, 220, 220},  // 6: cyan
        {255, 255, 255}, // 7: white
        {128, 128, 128}, {64, 64, 64}, {192, 128, 64}, {64, 128, 192},
        {128, 192, 64},  {192, 64, 128}, {64, 192, 128}, {32, 32, 32},
    };
    for (int i = 0; i < 16; ++i) {
        out.push_back(palette[i][0]);
        out.push_back(palette[i][1]);
        out.push_back(palette[i][2]);
    }

    // Netscape 2.0 looping application extension
    const uint8_t netscape[] = {0x21, 0xFF, 0x0B, 'N', 'E', 'T', 'S', 'C', 'A', 'P', 'E', '2', '.', '0',
                                0x03, 0x01, 0x00, 0x00, 0x00};
    out.insert(out.end(), netscape, netscape + sizeof(netscape));

    // Uncompressed 5-bit LZW encoder (minCodeSize=4, Clear=16, EOI=17; emit Clear every 12 pixels so code width stays 5).
    auto appendFrame = [&](int frameIdx) {
        // Graphic Control Extension: disposal=2 (restore bg), transparent flag=1, delay=10 (100ms), transpIdx=0
        const uint8_t gce[] = {0x21, 0xF9, 0x04, 0x09, 0x0A, 0x00, 0x00, 0x00};
        out.insert(out.end(), gce, gce + sizeof(gce));

        // Image Descriptor
        out.push_back(0x2C);
        pushU16(0);
        pushU16(0);
        pushU16(W);
        pushU16(H);
        out.push_back(0x00);

        // LZW Minimum Code Size = 4
        out.push_back(4);

        std::vector<uint8_t> bitStream;
        uint32_t bitBuf = 0;
        int bitCount = 0;
        auto emitCode = [&](uint32_t code) {
            bitBuf |= (code << bitCount);
            bitCount += 5;
            while (bitCount >= 8) {
                bitStream.push_back(static_cast<uint8_t>(bitBuf & 0xFF));
                bitBuf >>= 8;
                bitCount -= 8;
            }
        };

        emitCode(16); // Clear
        int sinceClear = 0;
        for (int y = 0; y < H; ++y) {
            for (int x = 0; x < W; ++x) {
                uint8_t idx = 0; // transparent border
                if (x >= 4 && x < W - 4 && y >= 4 && y < H - 4) {
                    if (((x + y + frameIdx * 3) & 7) == 0)
                        idx = static_cast<uint8_t>(5 + (frameIdx % 3));
                    else
                        idx = static_cast<uint8_t>(1 + frameIdx);
                }
                emitCode(idx);
                if (++sinceClear == 12) {
                    emitCode(16);
                    sinceClear = 0;
                }
            }
        }
        emitCode(17); // EOI
        if (bitCount > 0)
            bitStream.push_back(static_cast<uint8_t>(bitBuf & 0xFF));

        // Write LZW sub-blocks (max 255 bytes each)
        size_t pos = 0;
        while (pos < bitStream.size()) {
            size_t chunk = (std::min)(static_cast<size_t>(255), bitStream.size() - pos);
            out.push_back(static_cast<uint8_t>(chunk));
            out.insert(out.end(), bitStream.begin() + pos, bitStream.begin() + pos + chunk);
            pos += chunk;
        }
        out.push_back(0x00); // Block terminator
    };

    for (int f = 0; f < 4; ++f)
        appendFrame(f);

    out.push_back(0x3B); // GIF Trailer

    std::ofstream ofs(path, std::ios::binary);
    if (!ofs)
        return false;
    ofs.write(reinterpret_cast<const char *>(out.data()), static_cast<std::streamsize>(out.size()));
    return ofs.good();
}

void testAnimTexAccel() {
    std::printf("[test] Real GDI+ AnimatedTexture Shared Cache, Prefetch & Fallback ...\n");
    Gdiplus::GdiplusStartupInput gdipIn;
    ULONG_PTR gdipToken = 0;
    CHECK(Gdiplus::GdiplusStartup(&gdipToken, &gdipIn, nullptr) == Gdiplus::Ok, "GdiplusStartup");

    namespace fs = std::filesystem;
    fs::path gifPath = fs::temp_directory_path() / L"mmd_turbo_test_anim.gif";
    CHECK(writeTestAnimatedGif(gifPath), "writeTestAnimatedGif");

    auto &accel = AnimTexAccel::instance();
    CHECK(accel.resolveGdiPlus(), "resolveGdiPlus");
    accel.clearState();
    accel.resetStats();
    accel.configure(true, 64, 2);

    // Load raw GDI+ functions for reference rendering
    HMODULE gdip = GetModuleHandleW(L"gdiplus.dll");
    auto loadFn = [&](const char *name) { return reinterpret_cast<void *>(GetProcAddress(gdip, name)); };
    auto rawLoad = reinterpret_cast<AnimTexAccel::FnLoadImageFromFile>(loadFn("GdipLoadImageFromFile"));
    auto rawSelect = reinterpret_cast<AnimTexAccel::FnSelectActiveFrame>(loadFn("GdipImageSelectActiveFrame"));
    auto rawCreateBmp =
        reinterpret_cast<AnimTexAccel::FnCreateBitmapFromScan0>(loadFn("GdipCreateBitmapFromScan0"));
    auto rawGetGfx =
        reinterpret_cast<AnimTexAccel::FnGetImageGraphicsContext>(loadFn("GdipGetImageGraphicsContext"));
    auto rawClear = reinterpret_cast<AnimTexAccel::FnGraphicsClear>(loadFn("GdipGraphicsClear"));
    auto rawDraw = reinterpret_cast<AnimTexAccel::FnDrawImageI>(loadFn("GdipDrawImageI"));
    auto rawFlush = reinterpret_cast<AnimTexAccel::FnFlush>(loadFn("GdipFlush"));
    auto rawDelGfx = reinterpret_cast<AnimTexAccel::FnDeleteGraphics>(loadFn("GdipDeleteGraphics"));
    auto rawDispose = reinterpret_cast<AnimTexAccel::FnDisposeImage>(loadFn("GdipDisposeImage"));
    auto rawGetDimList =
        reinterpret_cast<AnimTexAccel::FnGetFrameDimensionsList>(loadFn("GdipImageGetFrameDimensionsList"));
    auto rawGetFrameCount = reinterpret_cast<AnimTexAccel::FnGetFrameCount>(loadFn("GdipImageGetFrameCount"));
    auto rawTranslate =
        reinterpret_cast<GpStatus(WINAPI *)(GpGraphics *, float, float, int)>(loadFn("GdipTranslateWorldTransform"));

    // Reference decode for all 4 frames via unhooked GDI+
    GpImage *refImg = nullptr;
    CHECK(rawLoad(gifPath.c_str(), &refImg) == kGpOk && refImg != nullptr, "raw GdipLoadImageFromFile");
    GUID timeDim{};
    CHECK(rawGetDimList(refImg, &timeDim, 1) == kGpOk, "raw GetFrameDimensionsList");
    UINT frameCount = 0;
    CHECK(rawGetFrameCount(refImg, &timeDim, &frameCount) == kGpOk && frameCount == 4, "GIF must have 4 frames");

    constexpr UINT W = 32, H = 32;
    constexpr INT stride = static_cast<INT>(W * 4);
    std::vector<std::vector<uint8_t>> refPixels(4, std::vector<uint8_t>(W * H * 4, 0));
    for (UINT f = 0; f < 4; ++f) {
        CHECK(rawSelect(refImg, &timeDim, f) == kGpOk, "raw select frame");
        GpBitmap *bmp = nullptr;
        GpGraphics *gfx = nullptr;
        CHECK(rawCreateBmp(W, H, stride, kPixelFormat32bppARGB, refPixels[f].data(), &bmp) == kGpOk, "raw bmp");
        CHECK(rawGetGfx(reinterpret_cast<GpImage *>(bmp), &gfx) == kGpOk, "raw gfx");
        CHECK(rawClear(gfx, 0) == kGpOk, "raw clear");
        CHECK(rawDraw(gfx, refImg, 0, 0) == kGpOk, "raw draw");
        CHECK(rawFlush(gfx, kFlushIntentionSync) == kGpOk, "raw flush");
        rawDelGfx(gfx);
        rawDispose(reinterpret_cast<GpImage *>(bmp));
    }
    // Verify frames are actually distinct and have both transparent & opaque pixels
    CHECK(refPixels[0] != refPixels[1] && refPixels[1] != refPixels[2], "GIF frames must be visually distinct");
    CHECK(refPixels[0][3] == 0, "Corner pixel should be transparent (alpha=0)");
    CHECK(refPixels[0][(16 * W + 16) * 4 + 3] == 255, "Center pixel should be opaque (alpha=255)");

    // 1. Two independent handles pointing to the same GIF (simulating MaterialMap + LinearDepthMapRT)
    GpImage *imgA = nullptr;
    GpImage *imgB = nullptr;
    CHECK(accel.hookedLoadImageFromFile(gifPath.c_str(), &imgA) == kGpOk && imgA != nullptr, "hooked load A");
    CHECK(accel.hookedLoadImageFromFile(gifPath.c_str(), &imgB) == kGpOk && imgB != nullptr, "hooked load B");

    auto renderViaHook = [&](GpImage *img, UINT frame, std::vector<uint8_t> &outBuf) {
        outBuf.assign(W * H * 4, 0xCC);
        CHECK(accel.hookedSelectActiveFrame(img, &timeDim, frame) == kGpOk, "hooked select");
        GpBitmap *bmp = nullptr;
        GpGraphics *gfx = nullptr;
        CHECK(accel.hookedCreateBitmapFromScan0(W, H, stride, kPixelFormat32bppARGB, outBuf.data(), &bmp) == kGpOk,
              "hooked bmp");
        CHECK(accel.hookedGetImageGraphicsContext(reinterpret_cast<GpImage *>(bmp), &gfx) == kGpOk, "hooked gfx");
        CHECK(accel.hookedGraphicsClear(gfx, 0) == kGpOk, "hooked clear");
        CHECK(accel.hookedDrawImageI(gfx, img, 0, 0) == kGpOk, "hooked draw");
        CHECK(accel.hookedFlush(gfx, kFlushIntentionSync) == kGpOk, "hooked flush");
        accel.hookedDeleteGraphics(gfx);
        accel.hookedDisposeImage(reinterpret_cast<GpImage *>(bmp));
    };

    std::vector<uint8_t> bufA, bufB;
    // Frame 0 on handle A -> cache miss + populates shared cache + triggers prefetch for frames 1, 2
    renderViaHook(imgA, 0, bufA);
    CHECK(bufA == refPixels[0], "Frame 0 handle A pixels must match reference bit-for-bit");
    auto st1 = accel.getStats();
    CHECK(st1.cacheMisses == 1 && st1.cacheHits == 0, "Frame 0 handle A should be 1 miss, 0 hits");

    // Frame 0 on handle B -> MUST hit shared cache!
    renderViaHook(imgB, 0, bufB);
    CHECK(bufB == refPixels[0], "Frame 0 handle B pixels must match reference bit-for-bit");
    auto st2 = accel.getStats();
    CHECK(st2.cacheHits == 1 && st2.cacheMisses == 1, "Frame 0 handle B must hit shared cache");

    // Wait briefly for background worker to prefetch frames 1 & 2
    for (int waitMs = 0; waitMs < 2000; waitMs += 20) {
        if (accel.getStats().prefetchDecoded >= 2)
            break;
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    auto stPre = accel.getStats();
    CHECK(stPre.prefetchDecoded >= 2, "Background worker should prefetch next 2 frames");

    // Request frames 1 and 2 on handle A -> MUST be cache hits from async prefetch!
    renderViaHook(imgA, 1, bufA);
    CHECK(bufA == refPixels[1], "Prefetched frame 1 pixels must match reference bit-for-bit");
    renderViaHook(imgA, 2, bufA);
    CHECK(bufA == refPixels[2], "Prefetched frame 2 pixels must match reference bit-for-bit");
    auto st3 = accel.getStats();
    CHECK(st3.cacheHits == 3 && st3.cacheMisses == 1, "Prefetched frames 1 & 2 must be cache hits");

    // 2. Fallback verification: offset draw (4, 2) and non-identity world transform
    std::vector<uint8_t> refOffset(W * H * 4, 0), hookOffset(W * H * 4, 0);
    {
        rawSelect(refImg, &timeDim, 3);
        GpBitmap *bmp = nullptr;
        GpGraphics *gfx = nullptr;
        rawCreateBmp(W, H, stride, kPixelFormat32bppARGB, refOffset.data(), &bmp);
        rawGetGfx(reinterpret_cast<GpImage *>(bmp), &gfx);
        rawClear(gfx, 0xFF102030);
        rawDraw(gfx, refImg, 4, 2);
        rawFlush(gfx, kFlushIntentionSync);
        rawDelGfx(gfx);
        rawDispose(reinterpret_cast<GpImage *>(bmp));
    }
    {
        accel.hookedSelectActiveFrame(imgA, &timeDim, 3);
        GpBitmap *bmp = nullptr;
        GpGraphics *gfx = nullptr;
        accel.hookedCreateBitmapFromScan0(W, H, stride, kPixelFormat32bppARGB, hookOffset.data(), &bmp);
        accel.hookedGetImageGraphicsContext(reinterpret_cast<GpImage *>(bmp), &gfx);
        accel.hookedGraphicsClear(gfx, 0xFF102030);
        accel.hookedDrawImageI(gfx, imgA, 4, 2);
        accel.hookedFlush(gfx, kFlushIntentionSync);
        accel.hookedDeleteGraphics(gfx);
        accel.hookedDisposeImage(reinterpret_cast<GpImage *>(bmp));
    }
    CHECK(hookOffset == refOffset, "Fallback offset/non-zero clear output must match reference bit-for-bit");
    CHECK(accel.getStats().fallbacks >= 1, "Unsupported draw condition must trigger fallback counter");

    // Non-identity transform fallback
    if (rawTranslate) {
        std::vector<uint8_t> refXform(W * H * 4, 0), hookXform(W * H * 4, 0);
        {
            rawSelect(refImg, &timeDim, 1);
            GpBitmap *bmp = nullptr;
            GpGraphics *gfx = nullptr;
            rawCreateBmp(W, H, stride, kPixelFormat32bppARGB, refXform.data(), &bmp);
            rawGetGfx(reinterpret_cast<GpImage *>(bmp), &gfx);
            rawClear(gfx, 0);
            rawTranslate(gfx, 3.0f, 5.0f, 0);
            rawDraw(gfx, refImg, 0, 0);
            rawFlush(gfx, kFlushIntentionSync);
            rawDelGfx(gfx);
            rawDispose(reinterpret_cast<GpImage *>(bmp));
        }
        {
            accel.hookedSelectActiveFrame(imgB, &timeDim, 1);
            GpBitmap *bmp = nullptr;
            GpGraphics *gfx = nullptr;
            accel.hookedCreateBitmapFromScan0(W, H, stride, kPixelFormat32bppARGB, hookXform.data(), &bmp);
            accel.hookedGetImageGraphicsContext(reinterpret_cast<GpImage *>(bmp), &gfx);
            accel.hookedGraphicsClear(gfx, 0);
            rawTranslate(gfx, 3.0f, 5.0f, 0);
            accel.hookedDrawImageI(gfx, imgB, 0, 0);
            accel.hookedFlush(gfx, kFlushIntentionSync);
            accel.hookedDeleteGraphics(gfx);
            accel.hookedDisposeImage(reinterpret_cast<GpImage *>(bmp));
        }
        CHECK(hookXform == refXform, "Fallback transformed draw must match reference bit-for-bit");
        CHECK(accel.getStats().fallbacks >= 2, "Transformed draw must trigger fallback counter");
    }

    // 3. LRU eviction test (each 32x32x4 frame = 4096 bytes; set budget to 8192 bytes -> max 2 frames)
    accel.setMaxCacheBytes(8192);
    auto stEvict = accel.getStats();
    CHECK(stEvict.cachedEntries <= 2 && stEvict.evictions >= 1, "LRU eviction must enforce cache budget");

    std::printf("  [ok] AnimTex stats: hits=%llu misses=%llu prefetch=%llu skipSel=%llu fallbacks=%llu evictions=%llu\n",
                static_cast<unsigned long long>(stEvict.cacheHits),
                static_cast<unsigned long long>(stEvict.cacheMisses),
                static_cast<unsigned long long>(stEvict.prefetchDecoded),
                static_cast<unsigned long long>(stEvict.skippedSelectFrame),
                static_cast<unsigned long long>(stEvict.fallbacks),
                static_cast<unsigned long long>(stEvict.evictions));

    accel.hookedDisposeImage(imgA);
    accel.hookedDisposeImage(imgB);
    rawDispose(refImg);
    accel.shutdown();
    Gdiplus::GdiplusShutdown(gdipToken);

    std::error_code ec;
    fs::remove(gifPath, ec);
}

bool getPngEncoderClsid(CLSID *outClsid) {
    UINT num = 0, size = 0;
    Gdiplus::GetImageEncodersSize(&num, &size);
    if (size == 0)
        return false;
    std::vector<uint8_t> buf(size);
    auto *encoders = reinterpret_cast<Gdiplus::ImageCodecInfo *>(buf.data());
    if (Gdiplus::GetImageEncoders(num, size, encoders) != Gdiplus::Ok)
        return false;
    for (UINT i = 0; i < num; ++i) {
        if (encoders[i].MimeType && std::wcscmp(encoders[i].MimeType, L"image/png") == 0) {
            *outClsid = encoders[i].Clsid;
            return true;
        }
    }
    return false;
}

IStream *createTestPngStream(UINT w, UINT h, int frameIdx, const CLSID &pngClsid) {
    std::vector<uint8_t> pixels(static_cast<size_t>(w) * h * 4);
    for (UINT y = 0; y < h; ++y) {
        uint8_t *row = pixels.data() + static_cast<size_t>(y) * w * 4;
        for (UINT x = 0; x < w; ++x) {
            const uint8_t b = static_cast<uint8_t>((x + frameIdx * 37) & 0xFF);
            const uint8_t g = static_cast<uint8_t>((y + frameIdx * 53) & 0xFF);
            const uint8_t r = static_cast<uint8_t>(((x ^ y) + frameIdx * 71) & 0xFF);
            const uint8_t a = (x < 16 && y < 16 && ((x + y) & 1)) ? 0 : 255;
            row[x * 4 + 0] = b;
            row[x * 4 + 1] = g;
            row[x * 4 + 2] = r;
            row[x * 4 + 3] = a;
        }
    }
    Gdiplus::Bitmap srcBmp(static_cast<INT>(w), static_cast<INT>(h), static_cast<INT>(w * 4), PixelFormat32bppARGB,
                           pixels.data());
    if (srcBmp.GetLastStatus() != Gdiplus::Ok)
        return nullptr;
    IStream *stream = nullptr;
    if (FAILED(CreateStreamOnHGlobal(nullptr, TRUE, &stream)) || !stream)
        return nullptr;
    if (srcBmp.Save(stream, &pngClsid, nullptr) != Gdiplus::Ok) {
        stream->Release();
        return nullptr;
    }
    LARGE_INTEGER zero{};
    stream->Seek(zero, STREAM_SEEK_SET, nullptr);
    return stream;
}

void testApngStreamFastPath() {
    std::printf("[test] APNG / Stream Fast-Path & 1920x1080 Multi-Frame Benchmark ...\n");
    Gdiplus::GdiplusStartupInput gdipIn;
    ULONG_PTR gdipToken = 0;
    CHECK(Gdiplus::GdiplusStartup(&gdipToken, &gdipIn, nullptr) == Gdiplus::Ok, "GdiplusStartup (APNG)");

    CLSID pngClsid{};
    CHECK(getPngEncoderClsid(&pngClsid), "getPngEncoderClsid");

    auto &accel = AnimTexAccel::instance();
    CHECK(accel.resolveGdiPlus(), "resolveGdiPlus (APNG)");
    accel.clearState();
    accel.resetStats();
    accel.configure(true, 18, 0);
    // 18 MB budget holds 2 frames of 1920x1080x4 (~15.8 MB) so frames 2 & 3 trigger eviction and buffer pool reuse.
    accel.setMaxCacheBytes(18u * 1024u * 1024u);

    HMODULE gdip = GetModuleHandleW(L"gdiplus.dll");
    auto loadFn = [&](const char *name) { return reinterpret_cast<void *>(GetProcAddress(gdip, name)); };
    using FnLoadStreamICM = GpStatus(WINAPI *)(IStream *, GpImage **);
    using FnBitmapLockBits = GpStatus(WINAPI *)(GpBitmap *, const Gdiplus::Rect *, UINT, INT, Gdiplus::BitmapData *);
    using FnBitmapUnlockBits = GpStatus(WINAPI *)(GpBitmap *, Gdiplus::BitmapData *);

    auto rawLoadStreamICM = reinterpret_cast<FnLoadStreamICM>(loadFn("GdipLoadImageFromStreamICM"));
    auto rawCreateBmp =
        reinterpret_cast<AnimTexAccel::FnCreateBitmapFromScan0>(loadFn("GdipCreateBitmapFromScan0"));
    auto rawGetGfx =
        reinterpret_cast<AnimTexAccel::FnGetImageGraphicsContext>(loadFn("GdipGetImageGraphicsContext"));
    auto rawClear = reinterpret_cast<AnimTexAccel::FnGraphicsClear>(loadFn("GdipGraphicsClear"));
    auto rawDraw = reinterpret_cast<AnimTexAccel::FnDrawImageI>(loadFn("GdipDrawImageI"));
    auto rawFlush = reinterpret_cast<AnimTexAccel::FnFlush>(loadFn("GdipFlush"));
    auto rawDelGfx = reinterpret_cast<AnimTexAccel::FnDeleteGraphics>(loadFn("GdipDeleteGraphics"));
    auto rawDispose = reinterpret_cast<AnimTexAccel::FnDisposeImage>(loadFn("GdipDisposeImage"));
    auto rawLockBits = reinterpret_cast<FnBitmapLockBits>(loadFn("GdipBitmapLockBits"));
    auto rawUnlockBits = reinterpret_cast<FnBitmapUnlockBits>(loadFn("GdipBitmapUnlockBits"));

    CHECK(rawLoadStreamICM != nullptr && rawLockBits != nullptr && rawUnlockBits != nullptr,
          "Resolve raw GDI+ stream/LockBits functions");

    constexpr UINT W = 1920, H = 1080;
    constexpr INT stride = static_cast<INT>(W * 4);
    constexpr int kNumFrames = 4;

    std::array<IStream *, kNumFrames> streams{};
    for (int f = 0; f < kNumFrames; ++f) {
        streams[f] = createTestPngStream(W, H, f, pngClsid);
        CHECK(streams[f] != nullptr, "createTestPngStream 1920x1080");
    }

    auto rewindStream = [](IStream *s) {
        LARGE_INTEGER zero{};
        s->Seek(zero, STREAM_SEEK_SET, nullptr);
    };

    auto decodeReference = [&](IStream *s, std::vector<uint8_t> &outBuf) {
        rewindStream(s);
        outBuf.assign(static_cast<size_t>(W) * H * 4, 0);
        GpImage *img = nullptr;
        GpBitmap *bmp = nullptr;
        GpGraphics *gfx = nullptr;
        CHECK(rawLoadStreamICM(s, &img) == kGpOk && img != nullptr, "raw GdipLoadImageFromStreamICM");
        CHECK(rawCreateBmp(W, H, stride, kPixelFormat32bppARGB, outBuf.data(), &bmp) == kGpOk, "raw bmp 1080p");
        CHECK(rawGetGfx(reinterpret_cast<GpImage *>(bmp), &gfx) == kGpOk, "raw gfx 1080p");
        CHECK(rawClear(gfx, 0) == kGpOk, "raw clear 1080p");
        CHECK(rawDraw(gfx, img, 0, 0) == kGpOk, "raw draw 1080p");
        CHECK(rawFlush(gfx, kFlushIntentionSync) == kGpOk, "raw flush 1080p");
        rawDelGfx(gfx);
        rawDispose(reinterpret_cast<GpImage *>(bmp));
        rawDispose(img);
    };

    auto decodeHookedScan0 = [&](IStream *s, std::vector<uint8_t> &outBuf) {
        rewindStream(s);
        outBuf.assign(static_cast<size_t>(W) * H * 4, 0xCC);
        GpImage *img = nullptr;
        GpBitmap *bmp = nullptr;
        GpGraphics *gfx = nullptr;
        CHECK(accel.hookedLoadImageFromStreamCommon(s, &img, true) == kGpOk && img != nullptr,
              "hooked GdipLoadImageFromStreamICM (scan0)");
        CHECK(accel.hookedCreateBitmapFromScan0(W, H, stride, kPixelFormat32bppARGB, outBuf.data(), &bmp) == kGpOk,
              "hooked scan0 bmp 1080p");
        CHECK(accel.hookedGetImageGraphicsContext(reinterpret_cast<GpImage *>(bmp), &gfx) == kGpOk,
              "hooked scan0 gfx 1080p");
        CHECK(accel.hookedGraphicsClear(gfx, 0) == kGpOk, "hooked scan0 clear 1080p");
        CHECK(accel.hookedDrawImageI(gfx, img, 0, 0) == kGpOk, "hooked scan0 draw 1080p");
        CHECK(accel.hookedFlush(gfx, kFlushIntentionSync) == kGpOk, "hooked scan0 flush 1080p");
        accel.hookedDeleteGraphics(gfx);
        accel.hookedDisposeImage(reinterpret_cast<GpImage *>(bmp));
        accel.hookedDisposeImage(img);
    };

    auto decodeHookedNonScan0 = [&](IStream *s, std::vector<uint8_t> &outBuf) {
        rewindStream(s);
        outBuf.assign(static_cast<size_t>(W) * H * 4, 0);
        GpImage *img = nullptr;
        GpBitmap *bmp = nullptr;
        GpGraphics *gfx = nullptr;
        CHECK(accel.hookedLoadImageFromStreamCommon(s, &img, true) == kGpOk && img != nullptr,
              "hooked GdipLoadImageFromStreamICM (non-scan0)");
        CHECK(accel.hookedCreateBitmapFromScan0(W, H, 0, kPixelFormat32bppARGB, nullptr, &bmp) == kGpOk &&
                  bmp != nullptr,
              "hooked non-scan0 bmp 1080p");
        CHECK(accel.hookedGetImageGraphicsContext(reinterpret_cast<GpImage *>(bmp), &gfx) == kGpOk,
              "hooked non-scan0 gfx 1080p");
        CHECK(accel.hookedGraphicsClear(gfx, 0) == kGpOk, "hooked non-scan0 clear 1080p");
        CHECK(accel.hookedDrawImageI(gfx, img, 0, 0) == kGpOk, "hooked non-scan0 draw 1080p");
        CHECK(accel.hookedFlush(gfx, kFlushIntentionSync) == kGpOk, "hooked non-scan0 flush 1080p");
        accel.hookedDeleteGraphics(gfx);

        Gdiplus::Rect rect(0, 0, static_cast<INT>(W), static_cast<INT>(H));
        Gdiplus::BitmapData bd{};
        CHECK(rawLockBits(bmp, &rect, Gdiplus::ImageLockModeRead, kPixelFormat32bppARGB, &bd) == kGpOk,
              "raw GdipBitmapLockBits readback");
        const auto *srcBase = static_cast<const uint8_t *>(bd.Scan0);
        for (UINT y = 0; y < H; ++y) {
            std::memcpy(outBuf.data() + static_cast<size_t>(y) * W * 4,
                        srcBase + static_cast<ptrdiff_t>(y) * bd.Stride, static_cast<size_t>(W) * 4);
        }
        rawUnlockBits(bmp, &bd);
        accel.hookedDisposeImage(reinterpret_cast<GpImage *>(bmp));
        accel.hookedDisposeImage(img);
    };

    // Reference decode for frame 0 and frame 3
    std::vector<uint8_t> refFrame0, refFrame3, hookBuf;
    decodeReference(streams[0], refFrame0);
    decodeReference(streams[3], refFrame3);
    CHECK(refFrame0 != refFrame3, "1920x1080 PNG frames must be distinct");

    // 1. Cold decode (cache miss) on frame 0 + verify pixel identity
    double missTotalMs = 0.0;
    {
        const auto t0 = std::chrono::steady_clock::now();
        decodeHookedScan0(streams[0], hookBuf);
        missTotalMs += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
    }
    CHECK(hookBuf == refFrame0, "Frame 0 miss output must match reference bit-for-bit");

    // 2. Cache hits on frame 0 (both scan0 and non-scan0 destinations)
    decodeHookedScan0(streams[0], hookBuf);
    CHECK(hookBuf == refFrame0, "Frame 0 scan0 cache hit must match reference bit-for-bit");
    decodeHookedNonScan0(streams[0], hookBuf);
    CHECK(hookBuf == refFrame0, "Frame 0 non-scan0 cache hit must match reference bit-for-bit");

    // 3. Decode frames 1, 2, 3 (cache misses triggering eviction + buffer pool reuse)
    for (int f = 1; f < kNumFrames; ++f) {
        const auto t0 = std::chrono::steady_clock::now();
        decodeHookedScan0(streams[f], hookBuf);
        missTotalMs += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
    }
    CHECK(hookBuf == refFrame3, "Frame 3 post-eviction decode must match reference bit-for-bit");

    // Verify cached non-scan0 hit on frame 3 as well
    decodeHookedNonScan0(streams[3], hookBuf);
    CHECK(hookBuf == refFrame3, "Frame 3 non-scan0 cache hit must match reference bit-for-bit");

    const auto st = accel.getStats();
    CHECK(st.streamLoadSkipped > 0, "streamLoadSkipped must increment on cached stream hits");
    CHECK(st.cacheHits >= 3, "cacheHits must increment on repeated stream frames");
    CHECK(st.poolReuses > 0, "poolReuses must increment when evicting and reusing 1920x1080 buffers");
    CHECK(st.timeHashUs > 0, "timeHashUs must be non-zero");
    CHECK(st.timeHitDrawUs > 0, "timeHitDrawUs must be non-zero");
    CHECK(st.timeMissDecodeUs > 0, "timeMissDecodeUs must be non-zero");

    // 4. Micro-benchmark: 1920x1080 cache miss vs cache hit (scan0 & non-scan0)
    constexpr int kBenchHits = 10;
    const auto hitScan0T0 = std::chrono::steady_clock::now();
    for (int i = 0; i < kBenchHits; ++i)
        decodeHookedScan0(streams[3], hookBuf);
    const auto hitScan0T1 = std::chrono::steady_clock::now();

    const auto hitNonScan0T0 = std::chrono::steady_clock::now();
    for (int i = 0; i < kBenchHits; ++i)
        decodeHookedNonScan0(streams[3], hookBuf);
    const auto hitNonScan0T1 = std::chrono::steady_clock::now();

    const double hitScan0Ms = std::chrono::duration<double, std::milli>(hitScan0T1 - hitScan0T0).count() / kBenchHits;
    const double hitNonScan0Ms =
        std::chrono::duration<double, std::milli>(hitNonScan0T1 - hitNonScan0T0).count() / kBenchHits;
    const double missAvgMs = missTotalMs / static_cast<double>(kNumFrames);
    const double speedupScan0 = hitScan0Ms > 0.0 ? (missAvgMs / hitScan0Ms) : 0.0;
    const double speedupNonScan0 = hitNonScan0Ms > 0.0 ? (missAvgMs / hitNonScan0Ms) : 0.0;

    const auto stFinal = accel.getStats();
    std::printf("  [bench] 1920x1080 PNG Stream: miss=%.2f ms/f, hit(scan0)=%.2f ms/f (%.1fx), "
                "hit(non-scan0)=%.2f ms/f (%.1fx)\n",
                missAvgMs, hitScan0Ms, speedupScan0, hitNonScan0Ms, speedupNonScan0);
    std::printf("  [ok] APNG Stream stats: hits=%llu misses=%llu skipLoad=%llu lockCopy=%llu pool=%llu "
                "evict=%llu us(h/l/hit/miss)=%llu/%llu/%llu/%llu\n",
                static_cast<unsigned long long>(stFinal.cacheHits),
                static_cast<unsigned long long>(stFinal.cacheMisses),
                static_cast<unsigned long long>(stFinal.streamLoadSkipped),
                static_cast<unsigned long long>(stFinal.lockBitsFastCopies),
                static_cast<unsigned long long>(stFinal.poolReuses),
                static_cast<unsigned long long>(stFinal.evictions),
                static_cast<unsigned long long>(stFinal.timeHashUs),
                static_cast<unsigned long long>(stFinal.timeLoadUs),
                static_cast<unsigned long long>(stFinal.timeHitDrawUs),
                static_cast<unsigned long long>(stFinal.timeMissDecodeUs));

    for (auto *s : streams) {
        if (s)
            s->Release();
    }
    accel.shutdown();
    Gdiplus::GdiplusShutdown(gdipToken);
}

void testConfigAndDllExports() {
    std::printf("[test] Config INI & All 15 x64\\d3d9.dll Exports ...\n");
    Config defCfg;
    CHECK(defCfg.lazyFlush == true, "Default Config::lazyFlush must be true");

    namespace fs = std::filesystem;
    fs::path tmpIni = fs::temp_directory_path() / L"mmd_turbo_test.ini";
    {
        std::ofstream ofs(tmpIni);
        ofs << "[General]\nEnable=1\nNextD3D9= d3d9_next.dll \nStatsLog=1\nStatsIntervalFrames=120\n"
            << "[AnimatedTexture]\nAnimTextureAccel=1\nAnimCacheMaxMB=128\nAnimPrefetchFrames=3\n"
            << "[D3D9StateFilter]\nStateFilter=1\nStateFilterConstants=0\nStateBlockWrap=1\nStateBlockDiffApply=0\n"
            << "LazyFlush=0\n";
    }
    Config cfg = loadConfigFromFile(tmpIni);
    CHECK(cfg.enable == true, "INI Enable");
    CHECK(cfg.nextD3D9 == L"d3d9_next.dll", "INI NextD3D9 trim");
    CHECK(cfg.statsLog == true && cfg.statsIntervalFrames == 120, "INI StatsLog");
    CHECK(cfg.animCacheMaxMB == 128 && cfg.animPrefetchFrames == 3, "INI AnimatedTexture");
    CHECK(cfg.stateFilter == true && cfg.stateFilterConstants == false, "INI StateFilter");
    CHECK(cfg.stateBlockWrap == true && cfg.stateBlockDiffApply == false, "INI StateBlock");
    CHECK(cfg.lazyFlush == false, "INI LazyFlush=0");
    std::error_code ec;
    fs::remove(tmpIni, ec);

    HMODULE dll = LoadLibraryExW(L"x64\\d3d9.dll", nullptr, DONT_RESOLVE_DLL_REFERENCES);
    CHECK(dll != nullptr, "LoadLibraryExW(x64\\d3d9.dll)");
    if (dll) {
        static constexpr const char *kExpectedExports[] = {
            "Direct3DCreate9",
            "Direct3DCreate9Ex",
            "D3DPERF_BeginEvent",
            "D3DPERF_EndEvent",
            "D3DPERF_SetMarker",
            "D3DPERF_SetRegion",
            "D3DPERF_QueryRepeatFrame",
            "D3DPERF_SetOptions",
            "D3DPERF_GetStatus",
            "Direct3DShaderValidatorCreate9",
            "DebugSetMute",
            "DebugSetLevel",
            "Direct3D9EnableMaximizedWindowedModeShim",
            "PSGPError",
            "PSGPSampleTexture",
            "MmdD3D9Plugin_Query",
            "MmdD3D9Plugin_SetNext",
        };
        for (const char *expName : kExpectedExports) {
            if (GetProcAddress(dll, expName) == nullptr) {
                std::fprintf(stderr, "[FAIL] Missing x64\\d3d9.dll export: %s\n", expName);
                ++g_failures;
            }
        }
        FreeLibrary(dll);
    }
    std::printf("  [ok] Config & all 15 DLL exports verified\n");
}

} // namespace

int main() {
    testD3D9StateFilter();
    testLazyStateFlush();
    testAnimTexAccel();
    testApngStreamFastPath();
    testConfigAndDllExports();
    if (g_failures == 0) {
        std::printf("\nALL TESTS PASSED.\n");
        return 0;
    }
    std::fprintf(stderr, "\nFAILED: %d check(s) failed.\n", g_failures);
    return 1;
}
