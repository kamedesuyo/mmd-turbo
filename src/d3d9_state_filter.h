#pragma once

#include <windows.h>
#include <d3d9.h>
#include <array>
#include <atomic>
#include <cstdint>
#include <cstring>
#include <functional>
#include <memory>
#include <new>
#include <utility>
#include <vector>

#include "config.h"

namespace mmd_turbo {

struct StateFilterStats {
    uint64_t totalStateCalls = 0;
    uint64_t filteredStateCalls = 0;
    uint64_t totalConstCalls = 0;
    uint64_t filteredConstCalls = 0;
    uint64_t trimmedConstCalls = 0;
    uint64_t totalConstRegs = 0;
    uint64_t savedConstRegs = 0;
    uint64_t stateBlockDiffApplies = 0;
    uint64_t stateBlockFullApplies = 0;
    uint64_t stateBlockCapturesSkipped = 0;
    uint64_t resets = 0;
    uint64_t frames = 0;
    uint64_t lazyCancelledStates = 0;
    uint64_t lazyFlushedStates = 0;
    uint64_t lazyCancelledConsts = 0;
    uint64_t lazyFlushedConsts = 0;
    uint64_t lazyFlushCalls = 0;
    uint64_t shadowGetHits = 0;
    uint64_t flushByDraw = 0;
    uint64_t flushByOther = 0;
    uint64_t texUpdateCalls = 0;
    uint64_t texUpdateUs = 0;
};

constexpr size_t kMaxRenderStates = 256;
constexpr size_t kMaxSamplers = 21; // 0..15 pixel, 16=DMAP(256), 17..20=vertex(257..260)
constexpr size_t kMaxSamplerStates = 16;
constexpr size_t kMaxTexStages = 8;
constexpr size_t kMaxTexStageStates = 36;
constexpr size_t kMaxStreams = 16;
constexpr size_t kMaxVsConstF = 256;
constexpr size_t kMaxPsConstF = 256;
constexpr size_t kMaxConstI = 16;
constexpr size_t kMaxConstB = 16;

inline int mapSamplerIndex(DWORD sampler) {
    if (sampler < 16)
        return static_cast<int>(sampler);
    if (sampler >= D3DDMAPSAMPLER && sampler <= D3DVERTEXTEXTURESAMPLER3)
        return 16 + static_cast<int>(sampler - D3DDMAPSAMPLER);
    return -1;
}

inline DWORD unmapSamplerIndex(int idx) {
    if (idx < 16)
        return static_cast<DWORD>(idx);
    return D3DDMAPSAMPLER + static_cast<DWORD>(idx - 16);
}

struct StreamBinding {
    IDirect3DVertexBuffer9 *vb = nullptr;
    UINT offset = 0;
    UINT stride = 0;
    bool valid = false;
};

struct DeviceShadowState {
    std::array<DWORD, kMaxRenderStates> rsVal{};
    std::array<bool, kMaxRenderStates> rsValid{};

    std::array<std::array<DWORD, kMaxSamplerStates>, kMaxSamplers> sampVal{};
    std::array<std::array<bool, kMaxSamplerStates>, kMaxSamplers> sampValid{};

    std::array<std::array<DWORD, kMaxTexStageStates>, kMaxTexStages> tssVal{};
    std::array<std::array<bool, kMaxTexStageStates>, kMaxTexStages> tssValid{};

    std::array<IDirect3DBaseTexture9 *, kMaxSamplers> texVal{};
    std::array<bool, kMaxSamplers> texValid{};

    IDirect3DVertexShader9 *vsVal = nullptr;
    bool vsValid = false;

    IDirect3DPixelShader9 *psVal = nullptr;
    bool psValid = false;

    IDirect3DVertexDeclaration9 *declVal = nullptr;
    bool declValid = false;

    DWORD fvfVal = 0;
    bool fvfValid = false;

    IDirect3DIndexBuffer9 *indicesVal = nullptr;
    bool indicesValid = false;

    std::array<StreamBinding, kMaxStreams> streams{};

    std::array<float, kMaxVsConstF * 4> vsConstF{};
    std::array<bool, kMaxVsConstF> vsConstFValid{};

    std::array<float, kMaxPsConstF * 4> psConstF{};
    std::array<bool, kMaxPsConstF> psConstFValid{};

    std::array<int, kMaxConstI * 4> vsConstI{};
    std::array<bool, kMaxConstI> vsConstIValid{};

    std::array<int, kMaxConstI * 4> psConstI{};
    std::array<bool, kMaxConstI> psConstIValid{};

    std::array<WINBOOL, kMaxConstB> vsConstB{};
    std::array<bool, kMaxConstB> vsConstBValid{};

    std::array<WINBOOL, kMaxConstB> psConstB{};
    std::array<bool, kMaxConstB> psConstBValid{};

    void invalidateAll() {
        rsValid.fill(false);
        for (auto &row : sampValid)
            row.fill(false);
        for (auto &row : tssValid)
            row.fill(false);
        texValid.fill(false);
        vsValid = false;
        psValid = false;
        declValid = false;
        fvfValid = false;
        indicesValid = false;
        for (auto &s : streams)
            s.valid = false;
        vsConstFValid.fill(false);
        psConstFValid.fill(false);
        vsConstIValid.fill(false);
        psConstIValid.fill(false);
        vsConstBValid.fill(false);
        psConstBValid.fill(false);
    }

    void invalidatePixelState() {
        rsValid.fill(false);
        for (size_t i = 0; i < 16; ++i) {
            sampValid[i].fill(false);
            texValid[i] = false;
        }
        for (auto &row : tssValid)
            row.fill(false);
        psValid = false;
        psConstFValid.fill(false);
        psConstIValid.fill(false);
        psConstBValid.fill(false);
    }

    void invalidateVertexState() {
        rsValid.fill(false);
        for (size_t i = 16; i < kMaxSamplers; ++i) {
            sampValid[i].fill(false);
            texValid[i] = false;
        }
        vsValid = false;
        declValid = false;
        fvfValid = false;
        indicesValid = false;
        for (auto &s : streams)
            s.valid = false;
        vsConstFValid.fill(false);
        vsConstIValid.fill(false);
        vsConstBValid.fill(false);
    }
};

template <typename T>
inline void comReplace(T *&slot, T *next) {
    if (next)
        next->AddRef();
    if (slot)
        slot->Release();
    slot = next;
}

inline bool testBit(const std::array<uint64_t, 4> &m, size_t idx) {
    return (m[idx >> 6] & (1ULL << (idx & 63))) != 0;
}
inline void setBit(std::array<uint64_t, 4> &m, size_t idx) { m[idx >> 6] |= (1ULL << (idx & 63)); }
inline void clearBit(std::array<uint64_t, 4> &m, size_t idx) { m[idx >> 6] &= ~(1ULL << (idx & 63)); }
inline bool anyBit(const std::array<uint64_t, 4> &m) { return (m[0] | m[1] | m[2] | m[3]) != 0; }

inline bool testBit(uint16_t m, size_t idx) { return (m & static_cast<uint16_t>(1u << idx)) != 0; }
inline void setBit(uint16_t &m, size_t idx) { m |= static_cast<uint16_t>(1u << idx); }
inline void clearBit(uint16_t &m, size_t idx) { m &= static_cast<uint16_t>(~(1u << idx)); }
inline bool anyBit(uint16_t m) { return m != 0; }

class TurboDevice;

struct RecordedState {
    bool hasUntrackedState = false;

    std::array<bool, kMaxRenderStates> rsSet{};
    std::array<DWORD, kMaxRenderStates> rsVal{};

    std::array<std::array<bool, kMaxSamplerStates>, kMaxSamplers> sampSet{};
    std::array<std::array<DWORD, kMaxSamplerStates>, kMaxSamplers> sampVal{};

    std::array<std::array<bool, kMaxTexStageStates>, kMaxTexStages> tssSet{};
    std::array<std::array<DWORD, kMaxTexStageStates>, kMaxTexStages> tssVal{};

    std::array<bool, kMaxSamplers> texSet{};
    std::array<IDirect3DBaseTexture9 *, kMaxSamplers> texVal{};

    bool vsSet = false;
    IDirect3DVertexShader9 *vsVal = nullptr;

    bool psSet = false;
    IDirect3DPixelShader9 *psVal = nullptr;

    bool declSet = false;
    IDirect3DVertexDeclaration9 *declVal = nullptr;

    bool fvfSet = false;
    DWORD fvfVal = 0;

    bool indicesSet = false;
    IDirect3DIndexBuffer9 *indicesVal = nullptr;

    std::array<bool, kMaxStreams> streamSet{};
    std::array<StreamBinding, kMaxStreams> streamVal{};

    std::array<bool, kMaxVsConstF> vsConstFSet{};
    std::array<float, kMaxVsConstF * 4> vsConstF{};

    std::array<bool, kMaxPsConstF> psConstFSet{};
    std::array<float, kMaxPsConstF * 4> psConstF{};

    std::array<bool, kMaxConstI> vsConstISet{};
    std::array<int, kMaxConstI * 4> vsConstI{};

    std::array<bool, kMaxConstI> psConstISet{};
    std::array<int, kMaxConstI * 4> psConstI{};

    std::array<bool, kMaxConstB> vsConstBSet{};
    std::array<WINBOOL, kMaxConstB> vsConstB{};

    std::array<bool, kMaxConstB> psConstBSet{};
    std::array<WINBOOL, kMaxConstB> psConstB{};

    struct SampPair {
        uint8_t s;
        uint8_t t;
    };
    struct RegRange {
        uint16_t start;
        uint16_t count;
    };
    std::vector<uint16_t> rsList;
    std::vector<SampPair> sampList;
    std::vector<uint8_t> texList;
    std::vector<SampPair> tssList;
    std::vector<uint8_t> streamList;
    std::vector<RegRange> vsConstFRanges;
    std::vector<RegRange> psConstFRanges;
    std::vector<RegRange> vsConstIRanges;
    std::vector<RegRange> psConstIRanges;
    std::vector<RegRange> vsConstBRanges;
    std::vector<RegRange> psConstBRanges;
    bool sparseBuilt = false;

    static void collectRanges(const bool *setArr, size_t maxRegs, std::vector<RegRange> &out) {
        out.clear();
        size_t i = 0;
        while (i < maxRegs) {
            if (!setArr[i]) {
                ++i;
                continue;
            }
            size_t start = i;
            while (i < maxRegs && setArr[i])
                ++i;
            out.push_back(RegRange{static_cast<uint16_t>(start), static_cast<uint16_t>(i - start)});
        }
    }

    void buildSparseLists() {
        rsList.clear();
        for (size_t i = 0; i < kMaxRenderStates; ++i)
            if (rsSet[i])
                rsList.push_back(static_cast<uint16_t>(i));
        sampList.clear();
        texList.clear();
        for (size_t s = 0; s < kMaxSamplers; ++s) {
            for (size_t t = 0; t < kMaxSamplerStates; ++t)
                if (sampSet[s][t])
                    sampList.push_back(SampPair{static_cast<uint8_t>(s), static_cast<uint8_t>(t)});
            if (texSet[s])
                texList.push_back(static_cast<uint8_t>(s));
        }
        tssList.clear();
        for (size_t s = 0; s < kMaxTexStages; ++s)
            for (size_t t = 0; t < kMaxTexStageStates; ++t)
                if (tssSet[s][t])
                    tssList.push_back(SampPair{static_cast<uint8_t>(s), static_cast<uint8_t>(t)});
        streamList.clear();
        for (size_t i = 0; i < kMaxStreams; ++i)
            if (streamSet[i])
                streamList.push_back(static_cast<uint8_t>(i));
        collectRanges(vsConstFSet.data(), kMaxVsConstF, vsConstFRanges);
        collectRanges(psConstFSet.data(), kMaxPsConstF, psConstFRanges);
        collectRanges(vsConstISet.data(), kMaxConstI, vsConstIRanges);
        collectRanges(psConstISet.data(), kMaxConstI, psConstIRanges);
        collectRanges(vsConstBSet.data(), kMaxConstB, vsConstBRanges);
        collectRanges(psConstBSet.data(), kMaxConstB, psConstBRanges);
        sparseBuilt = true;
    }

    RecordedState() = default;
    RecordedState(const RecordedState &) = delete;
    RecordedState &operator=(const RecordedState &) = delete;

    ~RecordedState() { releaseCom(); }

    void releaseCom() {
        for (size_t i = 0; i < kMaxSamplers; ++i) {
            if (texVal[i]) {
                texVal[i]->Release();
                texVal[i] = nullptr;
            }
        }
        if (vsVal) {
            vsVal->Release();
            vsVal = nullptr;
        }
        if (psVal) {
            psVal->Release();
            psVal = nullptr;
        }
        if (declVal) {
            declVal->Release();
            declVal = nullptr;
        }
        if (indicesVal) {
            indicesVal->Release();
            indicesVal = nullptr;
        }
        for (size_t i = 0; i < kMaxStreams; ++i) {
            if (streamVal[i].vb) {
                streamVal[i].vb->Release();
                streamVal[i].vb = nullptr;
            }
        }
    }

    void invalidateMatchingShadow(DeviceShadowState &sh) const {
        for (uint16_t i : rsList)
            sh.rsValid[i] = false;
        for (const auto &p : sampList)
            sh.sampValid[p.s][p.t] = false;
        for (uint8_t s : texList)
            sh.texValid[s] = false;
        for (const auto &p : tssList)
            sh.tssValid[p.s][p.t] = false;
        if (vsSet)
            sh.vsValid = false;
        if (psSet)
            sh.psValid = false;
        if (declSet || fvfSet) {
            sh.declValid = false;
            sh.fvfValid = false;
        }
        if (indicesSet)
            sh.indicesValid = false;
        for (uint8_t i : streamList)
            sh.streams[i].valid = false;
        for (const auto &rg : vsConstFRanges)
            for (uint16_t i = 0; i < rg.count; ++i)
                sh.vsConstFValid[rg.start + i] = false;
        for (const auto &rg : psConstFRanges)
            for (uint16_t i = 0; i < rg.count; ++i)
                sh.psConstFValid[rg.start + i] = false;
        for (const auto &rg : vsConstIRanges)
            for (uint16_t i = 0; i < rg.count; ++i)
                sh.vsConstIValid[rg.start + i] = false;
        for (const auto &rg : psConstIRanges)
            for (uint16_t i = 0; i < rg.count; ++i)
                sh.psConstIValid[rg.start + i] = false;
        for (const auto &rg : vsConstBRanges)
            for (uint16_t i = 0; i < rg.count; ++i)
                sh.vsConstBValid[rg.start + i] = false;
        for (const auto &rg : psConstBRanges)
            for (uint16_t i = 0; i < rg.count; ++i)
                sh.psConstBValid[rg.start + i] = false;
    }

    bool captureFromDevice(TurboDevice &dev);
};

// Final rather than virtual destructor so COM vtable layout stays ABI-compatible with IDirect3DStateBlock9.
class TurboStateBlock final : public IDirect3DStateBlock9 {
  public:
    IDirect3DStateBlock9 *inner = nullptr;
    TurboDevice *device = nullptr;
    D3DSTATEBLOCKTYPE blockType = D3DSBT_ALL;
    bool isCustomBlock = false;
    bool canDiffApply = false;
    std::unique_ptr<RecordedState> recorded;
    std::atomic<ULONG> refs{1};

    TurboStateBlock(IDirect3DStateBlock9 *sb, TurboDevice *dev, D3DSTATEBLOCKTYPE type);
    TurboStateBlock(IDirect3DStateBlock9 *sb, TurboDevice *dev, std::unique_ptr<RecordedState> rec);
    ~TurboStateBlock();

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void **ppvObj) override {
        if (!ppvObj)
            return E_POINTER;
        *ppvObj = nullptr;
        if (IsEqualIID(riid, IID_IUnknown) || IsEqualIID(riid, IID_IDirect3DStateBlock9)) {
            *ppvObj = this;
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

// Final rather than virtual destructor so COM vtable layout stays ABI-compatible with IDirect3DDevice9.
class TurboDevice final : public IDirect3DDevice9 {
  public:
    enum DirtyGroupBit : uint32_t {
        kDirtyRS = 1u << 0,
        kDirtySamp = 1u << 1,
        kDirtyTSS = 1u << 2,
        kDirtyTex = 1u << 3,
        kDirtyMisc = 1u << 4,
        kDirtyStream = 1u << 5,
        kDirtyVsConstF = 1u << 6,
        kDirtyPsConstF = 1u << 7,
        kDirtyVsConstI = 1u << 8,
        kDirtyPsConstI = 1u << 9,
        kDirtyVsConstB = 1u << 10,
        kDirtyPsConstB = 1u << 11,
    };
    enum MiscDirtyBit : uint32_t {
        kMiscVS = 1u << 0,
        kMiscPS = 1u << 1,
        kMiscDecl = 1u << 2,
        kMiscFVF = 1u << 3,
        kMiscIndices = 1u << 4,
    };

    IDirect3DDevice9 *inner = nullptr;
    IDirect3D9 *factory = nullptr;
    Config cfg;
    DeviceShadowState shadow;
    // Pending values for lazy flush; COM pointers in desired hold an owning AddRef only while their dirty bit is set.
    DeviceShadowState desired;
    uint32_t dirtyGroups = 0;
    std::array<uint64_t, 4> rsDirty{};
    std::array<uint16_t, kMaxSamplers> sampDirty{};
    uint32_t sampAnyDirty = 0;
    std::array<uint64_t, kMaxTexStages> tssDirty{};
    uint8_t tssAnyDirty = 0;
    uint32_t texDirty = 0;
    uint32_t miscDirty = 0;
    uint16_t streamDirty = 0;
    std::array<uint64_t, 4> vsConstFDirty{};
    std::array<uint64_t, 4> psConstFDirty{};
    uint16_t vsConstIDirty = 0;
    uint16_t psConstIDirty = 0;
    uint16_t vsConstBDirty = 0;
    uint16_t psConstBDirty = 0;

    StateFilterStats stats;
    std::unique_ptr<RecordedState> activeRecording;
    std::function<void(const StateFilterStats &)> onPresentCallback;
    std::atomic<ULONG> refs{1};

    TurboDevice(IDirect3DDevice9 *dev, IDirect3D9 *fac, const Config &c)
        : inner(dev), factory(fac), cfg(c) {
        if (factory)
            factory->AddRef();
    }

    static bool isProcessShuttingDown() {
        using Fn = BOOLEAN (WINAPI *)();
        static Fn fn = reinterpret_cast<Fn>(reinterpret_cast<void *>(
            GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "RtlDllShutdownInProgress")));
        return fn && fn() != 0;
    }

    ~TurboDevice() {
        // Skip D3D9 COM releases during ExitProcess to avoid driver DestroyDevice deadlocks.
        if (isProcessShuttingDown())
            return;
        // Release pending COM references before releasing inner device.
        discardPending();
        activeRecording.reset();
        if (inner)
            inner->Release();
        if (factory)
            factory->Release();
    }

    bool isRecording() const { return activeRecording != nullptr; }
    bool isLazyActive() const { return cfg.stateFilter && cfg.lazyFlush; }

    void markUntrackedIfRecording() {
        if (activeRecording)
            activeRecording->hasUntrackedState = true;
    }

    void discardPending() {
        if (!dirtyGroups)
            return;
        if (dirtyGroups & kDirtyTex) {
            uint32_t mask = texDirty;
            while (mask) {
                int sIdx = __builtin_ctz(mask);
                mask &= (mask - 1);
                if (desired.texVal[sIdx]) {
                    desired.texVal[sIdx]->Release();
                    desired.texVal[sIdx] = nullptr;
                }
            }
            texDirty = 0;
        }
        if (dirtyGroups & kDirtyMisc) {
            if ((miscDirty & kMiscVS) && desired.vsVal) {
                desired.vsVal->Release();
                desired.vsVal = nullptr;
            }
            if ((miscDirty & kMiscPS) && desired.psVal) {
                desired.psVal->Release();
                desired.psVal = nullptr;
            }
            if ((miscDirty & kMiscDecl) && desired.declVal) {
                desired.declVal->Release();
                desired.declVal = nullptr;
            }
            if ((miscDirty & kMiscIndices) && desired.indicesVal) {
                desired.indicesVal->Release();
                desired.indicesVal = nullptr;
            }
            miscDirty = 0;
        }
        if (dirtyGroups & kDirtyStream) {
            uint32_t mask = streamDirty;
            while (mask) {
                int i = __builtin_ctz(mask);
                mask &= (mask - 1);
                if (desired.streams[i].vb) {
                    desired.streams[i].vb->Release();
                    desired.streams[i].vb = nullptr;
                }
            }
            streamDirty = 0;
        }
        rsDirty.fill(0);
        sampDirty.fill(0);
        sampAnyDirty = 0;
        tssDirty.fill(0);
        tssAnyDirty = 0;
        vsConstFDirty.fill(0);
        psConstFDirty.fill(0);
        vsConstIDirty = 0;
        psConstIDirty = 0;
        vsConstBDirty = 0;
        psConstBDirty = 0;
        dirtyGroups = 0;
    }

    static int64_t qpcNow() {
        LARGE_INTEGER li{};
        QueryPerformanceCounter(&li);
        return li.QuadPart;
    }

    static uint64_t qpcElapsedUs(int64_t start) {
        static const double invFreqUs = []() {
            LARGE_INTEGER freq{};
            QueryPerformanceFrequency(&freq);
            return freq.QuadPart > 0 ? (1000000.0 / static_cast<double>(freq.QuadPart)) : 0.0;
        }();
        int64_t diff = qpcNow() - start;
        return diff > 0 ? static_cast<uint64_t>(static_cast<double>(diff) * invFreqUs) : 0;
    }

    void flushPending(bool fromDraw = false) {
        if (!dirtyGroups)
            return;
        stats.lazyFlushCalls++;
        if (fromDraw)
            stats.flushByDraw++;
        else
            stats.flushByOther++;
        const uint32_t groups = dirtyGroups;
        dirtyGroups = 0;

        if (groups & kDirtyRS) {
            for (size_t w = 0; w < 4; ++w) {
                uint64_t mask = rsDirty[w];
                if (!mask)
                    continue;
                rsDirty[w] = 0;
                while (mask) {
                    int bit = __builtin_ctzll(mask);
                    mask &= (mask - 1);
                    size_t idx = (w << 6) + static_cast<size_t>(bit);
                    DWORD val = desired.rsVal[idx];
                    HRESULT hr = inner->SetRenderState(static_cast<D3DRENDERSTATETYPE>(idx), val);
                    if (SUCCEEDED(hr)) {
                        shadow.rsVal[idx] = val;
                        shadow.rsValid[idx] = true;
                    }
                    stats.lazyFlushedStates++;
                }
            }
        }
        if (groups & kDirtySamp) {
            uint32_t sMask = sampAnyDirty;
            sampAnyDirty = 0;
            while (sMask) {
                int sIdx = __builtin_ctz(sMask);
                sMask &= (sMask - 1);
                uint32_t tMask = sampDirty[sIdx];
                sampDirty[sIdx] = 0;
                DWORD d3dSamp = unmapSamplerIndex(sIdx);
                while (tMask) {
                    int tIdx = __builtin_ctz(tMask);
                    tMask &= (tMask - 1);
                    DWORD val = desired.sampVal[sIdx][tIdx];
                    HRESULT hr = inner->SetSamplerState(d3dSamp, static_cast<D3DSAMPLERSTATETYPE>(tIdx), val);
                    if (SUCCEEDED(hr)) {
                        shadow.sampVal[sIdx][tIdx] = val;
                        shadow.sampValid[sIdx][tIdx] = true;
                    }
                    stats.lazyFlushedStates++;
                }
            }
        }
        if (groups & kDirtyTSS) {
            uint32_t sMask = tssAnyDirty;
            tssAnyDirty = 0;
            while (sMask) {
                int stage = __builtin_ctz(sMask);
                sMask &= (sMask - 1);
                uint64_t tMask = tssDirty[stage];
                tssDirty[stage] = 0;
                while (tMask) {
                    int tIdx = __builtin_ctzll(tMask);
                    tMask &= (tMask - 1);
                    DWORD val = desired.tssVal[stage][tIdx];
                    HRESULT hr = inner->SetTextureStageState(static_cast<DWORD>(stage),
                                                             static_cast<D3DTEXTURESTAGESTATETYPE>(tIdx), val);
                    if (SUCCEEDED(hr)) {
                        shadow.tssVal[stage][tIdx] = val;
                        shadow.tssValid[stage][tIdx] = true;
                    }
                    stats.lazyFlushedStates++;
                }
            }
        }
        if (groups & kDirtyTex) {
            uint32_t mask = texDirty;
            texDirty = 0;
            while (mask) {
                int sIdx = __builtin_ctz(mask);
                mask &= (mask - 1);
                IDirect3DBaseTexture9 *tex = desired.texVal[sIdx];
                HRESULT hr = inner->SetTexture(unmapSamplerIndex(sIdx), tex);
                if (SUCCEEDED(hr)) {
                    shadow.texVal[sIdx] = tex;
                    shadow.texValid[sIdx] = true;
                }
                desired.texVal[sIdx] = nullptr;
                if (tex)
                    tex->Release();
                stats.lazyFlushedStates++;
            }
        }
        if (groups & kDirtyMisc) {
            uint32_t m = miscDirty;
            miscDirty = 0;
            if (m & kMiscVS) {
                IDirect3DVertexShader9 *vs = desired.vsVal;
                HRESULT hr = inner->SetVertexShader(vs);
                if (SUCCEEDED(hr)) {
                    shadow.vsVal = vs;
                    shadow.vsValid = true;
                }
                desired.vsVal = nullptr;
                if (vs)
                    vs->Release();
                stats.lazyFlushedStates++;
            }
            if (m & kMiscPS) {
                IDirect3DPixelShader9 *ps = desired.psVal;
                HRESULT hr = inner->SetPixelShader(ps);
                if (SUCCEEDED(hr)) {
                    shadow.psVal = ps;
                    shadow.psValid = true;
                }
                desired.psVal = nullptr;
                if (ps)
                    ps->Release();
                stats.lazyFlushedStates++;
            }
            if (m & kMiscDecl) {
                IDirect3DVertexDeclaration9 *decl = desired.declVal;
                HRESULT hr = inner->SetVertexDeclaration(decl);
                if (SUCCEEDED(hr)) {
                    shadow.declVal = decl;
                    shadow.declValid = true;
                    shadow.fvfValid = false;
                }
                desired.declVal = nullptr;
                if (decl)
                    decl->Release();
                stats.lazyFlushedStates++;
            } else if (m & kMiscFVF) {
                DWORD fvf = desired.fvfVal;
                HRESULT hr = inner->SetFVF(fvf);
                if (SUCCEEDED(hr)) {
                    shadow.fvfVal = fvf;
                    shadow.fvfValid = true;
                    shadow.declValid = false;
                }
                stats.lazyFlushedStates++;
            }
            if (m & kMiscIndices) {
                IDirect3DIndexBuffer9 *ib = desired.indicesVal;
                HRESULT hr = inner->SetIndices(ib);
                if (SUCCEEDED(hr)) {
                    shadow.indicesVal = ib;
                    shadow.indicesValid = true;
                }
                desired.indicesVal = nullptr;
                if (ib)
                    ib->Release();
                stats.lazyFlushedStates++;
            }
        }
        if (groups & kDirtyStream) {
            uint32_t mask = streamDirty;
            streamDirty = 0;
            while (mask) {
                int i = __builtin_ctz(mask);
                mask &= (mask - 1);
                auto &des = desired.streams[i];
                IDirect3DVertexBuffer9 *vb = des.vb;
                HRESULT hr = inner->SetStreamSource(static_cast<UINT>(i), vb, des.offset, des.stride);
                if (SUCCEEDED(hr)) {
                    auto &comm = shadow.streams[i];
                    comm.vb = vb;
                    comm.offset = des.offset;
                    comm.stride = des.stride;
                    comm.valid = true;
                }
                des.vb = nullptr;
                if (vb)
                    vb->Release();
                stats.lazyFlushedStates++;
            }
        }
        if (groups & kDirtyVsConstF) {
            flushConstBank256<float, 4>(
                vsConstFDirty, desired.vsConstF, shadow.vsConstF, shadow.vsConstFValid,
                [&](UINT s, const float *d, UINT c) { return inner->SetVertexShaderConstantF(s, d, c); });
        }
        if (groups & kDirtyPsConstF) {
            flushConstBank256<float, 4>(
                psConstFDirty, desired.psConstF, shadow.psConstF, shadow.psConstFValid,
                [&](UINT s, const float *d, UINT c) { return inner->SetPixelShaderConstantF(s, d, c); });
        }
        if (groups & kDirtyVsConstI) {
            flushConstBank16<int, 4>(
                vsConstIDirty, desired.vsConstI, shadow.vsConstI, shadow.vsConstIValid,
                [&](UINT s, const int *d, UINT c) { return inner->SetVertexShaderConstantI(s, d, c); });
        }
        if (groups & kDirtyPsConstI) {
            flushConstBank16<int, 4>(
                psConstIDirty, desired.psConstI, shadow.psConstI, shadow.psConstIValid,
                [&](UINT s, const int *d, UINT c) { return inner->SetPixelShaderConstantI(s, d, c); });
        }
        if (groups & kDirtyVsConstB) {
            flushConstBank16<WINBOOL, 1>(
                vsConstBDirty, desired.vsConstB, shadow.vsConstB, shadow.vsConstBValid,
                [&](UINT s, const WINBOOL *d, UINT c) { return inner->SetVertexShaderConstantB(s, d, c); });
        }
        if (groups & kDirtyPsConstB) {
            flushConstBank16<WINBOOL, 1>(
                psConstBDirty, desired.psConstB, shadow.psConstB, shadow.psConstBValid,
                [&](UINT s, const WINBOOL *d, UINT c) { return inner->SetPixelShaderConstantB(s, d, c); });
        }
    }

#include "IDirect3DDevice9.inc"

  private:
    template <typename T, size_t ElemPerReg, typename ForwardFn>
    void flushConstBank256(std::array<uint64_t, 4> &dirtyMask,
                           std::array<T, 256 * ElemPerReg> &desiredBuf,
                           std::array<T, 256 * ElemPerReg> &commBuf,
                           std::array<bool, 256> &commValid,
                           ForwardFn &&forward) {
        constexpr size_t regBytes = ElemPerReg * sizeof(T);
        size_t w = 0;
        while (w < 4) {
            uint64_t bits = dirtyMask[w];
            if (!bits) {
                ++w;
                continue;
            }
            int startBit = __builtin_ctzll(bits);
            size_t runStart = (w << 6) + static_cast<size_t>(startBit);
            uint64_t shifted = bits >> startBit;
            uint64_t inv = ~shifted;
            size_t runLen = inv ? static_cast<size_t>(__builtin_ctzll(inv)) : 64;
            if (runLen == 64) {
                dirtyMask[w] = 0;
            } else {
                dirtyMask[w] &= ~(((1ULL << runLen) - 1ULL) << startBit);
            }
            if (static_cast<size_t>(startBit) + runLen == 64) {
                size_t nw = w + 1;
                while (nw < 4 && (dirtyMask[nw] & 1ULL)) {
                    uint64_t nInv = ~dirtyMask[nw];
                    if (nInv) {
                        size_t ext = static_cast<size_t>(__builtin_ctzll(nInv));
                        runLen += ext;
                        dirtyMask[nw] &= ~((1ULL << ext) - 1ULL);
                        break;
                    }
                    runLen += 64;
                    dirtyMask[nw] = 0;
                    ++nw;
                }
            }
            HRESULT hr = forward(static_cast<UINT>(runStart), &desiredBuf[runStart * ElemPerReg],
                                 static_cast<UINT>(runLen));
            if (SUCCEEDED(hr)) {
                std::memcpy(&commBuf[runStart * ElemPerReg], &desiredBuf[runStart * ElemPerReg],
                            runLen * regBytes);
                for (size_t i = 0; i < runLen; ++i)
                    commValid[runStart + i] = true;
            }
            stats.lazyFlushedConsts += runLen;
        }
    }

    template <typename T, size_t ElemPerReg, typename ForwardFn>
    void flushConstBank16(uint16_t &dirtyMask,
                          std::array<T, 16 * ElemPerReg> &desiredBuf,
                          std::array<T, 16 * ElemPerReg> &commBuf,
                          std::array<bool, 16> &commValid,
                          ForwardFn &&forward) {
        constexpr size_t regBytes = ElemPerReg * sizeof(T);
        uint32_t bits = dirtyMask;
        dirtyMask = 0;
        while (bits) {
            int startBit = __builtin_ctz(bits);
            uint32_t shifted = bits >> startBit;
            int runLen = __builtin_ctz(~shifted);
            bits &= ~(((1u << runLen) - 1u) << startBit);

            HRESULT hr = forward(static_cast<UINT>(startBit),
                                 &desiredBuf[static_cast<size_t>(startBit) * ElemPerReg],
                                 static_cast<UINT>(runLen));
            if (SUCCEEDED(hr)) {
                std::memcpy(&commBuf[static_cast<size_t>(startBit) * ElemPerReg],
                            &desiredBuf[static_cast<size_t>(startBit) * ElemPerReg],
                            static_cast<size_t>(runLen) * regBytes);
                for (int i = 0; i < runLen; ++i)
                    commValid[static_cast<size_t>(startBit + i)] = true;
            }
            stats.lazyFlushedConsts += static_cast<uint64_t>(runLen);
        }
    }

    template <typename T, size_t ElemPerReg, size_t MaxRegs, typename DirtyMask, typename ForwardFn>
    HRESULT filterConstants(UINT start, const T *data, UINT count,
                            std::array<T, MaxRegs * ElemPerReg> &shadowBuf,
                            std::array<bool, MaxRegs> &shadowValid,
                            std::array<T, MaxRegs * ElemPerReg> &desiredBuf,
                            DirtyMask &dirtyMask, uint32_t groupBit,
                            std::array<bool, MaxRegs> *recSet,
                            std::array<T, MaxRegs * ElemPerReg> *recBuf,
                            ForwardFn &&forward) {
        if (!data || count == 0)
            return forward(start, data, count);

        if (activeRecording) {
            if (start + count > MaxRegs) {
                activeRecording->hasUntrackedState = true;
            } else {
                for (UINT i = 0; i < count; ++i) {
                    (*recSet)[start + i] = true;
                    std::memcpy(&(*recBuf)[(start + i) * ElemPerReg],
                                &data[i * ElemPerReg], ElemPerReg * sizeof(T));
                }
            }
            return forward(start, data, count);
        }

        if (!cfg.stateFilter || !cfg.stateFilterConstants || start + count > MaxRegs) {
            HRESULT hr = forward(start, data, count);
            if (SUCCEEDED(hr) && start < MaxRegs) {
                UINT n = (std::min)(count, static_cast<UINT>(MaxRegs - start));
                for (UINT i = 0; i < n; ++i) {
                    UINT reg = start + i;
                    std::memcpy(&shadowBuf[reg * ElemPerReg], &data[i * ElemPerReg], ElemPerReg * sizeof(T));
                    shadowValid[reg] = true;
                    clearBit(dirtyMask, reg);
                }
                if (!anyBit(dirtyMask))
                    dirtyGroups &= ~groupBit;
            }
            return hr;
        }

        stats.totalConstCalls++;
        stats.totalConstRegs += count;

        constexpr size_t regBytes = ElemPerReg * sizeof(T);
        if (cfg.lazyFlush) {
            uint64_t sameCount = 0;
            uint64_t cancelledCount = 0;
            bool anyNewlyDirty = false;
            for (UINT i = 0; i < count; ++i) {
                UINT reg = start + i;
                const T *src = &data[i * ElemPerReg];
                if (testBit(dirtyMask, reg)) {
                    if (std::memcmp(&desiredBuf[reg * ElemPerReg], src, regBytes) == 0) {
                        ++sameCount;
                    } else if (shadowValid[reg] &&
                               std::memcmp(&shadowBuf[reg * ElemPerReg], src, regBytes) == 0) {
                        clearBit(dirtyMask, reg);
                        ++cancelledCount;
                    } else {
                        std::memcpy(&desiredBuf[reg * ElemPerReg], src, regBytes);
                    }
                } else {
                    if (shadowValid[reg] &&
                        std::memcmp(&shadowBuf[reg * ElemPerReg], src, regBytes) == 0) {
                        ++sameCount;
                    } else {
                        std::memcpy(&desiredBuf[reg * ElemPerReg], src, regBytes);
                        setBit(dirtyMask, reg);
                        anyNewlyDirty = true;
                    }
                }
            }
            const uint64_t saved = sameCount + cancelledCount;
            stats.savedConstRegs += saved;
            stats.lazyCancelledConsts += cancelledCount;
            if (saved == count)
                stats.filteredConstCalls++;
            if (anyNewlyDirty) {
                dirtyGroups |= groupBit;
            } else if (cancelledCount > 0 && !anyBit(dirtyMask)) {
                dirtyGroups &= ~groupBit;
            }
            return D3D_OK;
        }

        UINT firstDirty = count;
        UINT lastDirty = 0;
        for (UINT i = 0; i < count; ++i) {
            UINT reg = start + i;
            if (!shadowValid[reg] ||
                std::memcmp(&shadowBuf[reg * ElemPerReg], &data[i * ElemPerReg], regBytes) != 0) {
                if (firstDirty == count)
                    firstDirty = i;
                lastDirty = i;
            }
        }

        if (firstDirty == count) {
            stats.filteredConstCalls++;
            stats.savedConstRegs += count;
            return D3D_OK;
        }

        UINT dirtyCount = lastDirty - firstDirty + 1;
        if (dirtyCount < count) {
            stats.trimmedConstCalls++;
            stats.savedConstRegs += (count - dirtyCount);
        }

        HRESULT hr = forward(start + firstDirty, data + firstDirty * ElemPerReg, dirtyCount);
        if (SUCCEEDED(hr)) {
            for (UINT i = firstDirty; i <= lastDirty; ++i) {
                UINT reg = start + i;
                std::memcpy(&shadowBuf[reg * ElemPerReg], &data[i * ElemPerReg], regBytes);
                shadowValid[reg] = true;
            }
        }
        return hr;
    }
};

inline bool RecordedState::captureFromDevice(TurboDevice &dev) {
    DeviceShadowState &sh = dev.shadow;
    DeviceShadowState &des = dev.desired;
    IDirect3DDevice9 *rawDev = dev.inner;

    for (uint16_t i : rsList) {
        if (testBit(dev.rsDirty, i)) {
            rsVal[i] = des.rsVal[i];
            continue;
        }
        if (!sh.rsValid[i]) {
            DWORD v = 0;
            if (!rawDev || FAILED(rawDev->GetRenderState(static_cast<D3DRENDERSTATETYPE>(i), &v)))
                return false;
            sh.rsVal[i] = v;
            sh.rsValid[i] = true;
        }
        rsVal[i] = sh.rsVal[i];
    }
    for (const auto &p : sampList) {
        if (dev.sampDirty[p.s] & static_cast<uint16_t>(1u << p.t)) {
            sampVal[p.s][p.t] = des.sampVal[p.s][p.t];
            continue;
        }
        if (!sh.sampValid[p.s][p.t]) {
            DWORD v = 0;
            if (!rawDev || FAILED(rawDev->GetSamplerState(unmapSamplerIndex(p.s),
                                                          static_cast<D3DSAMPLERSTATETYPE>(p.t), &v)))
                return false;
            sh.sampVal[p.s][p.t] = v;
            sh.sampValid[p.s][p.t] = true;
        }
        sampVal[p.s][p.t] = sh.sampVal[p.s][p.t];
    }
    for (uint8_t s : texList) {
        if (dev.texDirty & (1u << s)) {
            comReplace(texVal[s], des.texVal[s]);
            continue;
        }
        if (!sh.texValid[s]) {
            IDirect3DBaseTexture9 *tex = nullptr;
            if (!rawDev || FAILED(rawDev->GetTexture(unmapSamplerIndex(s), &tex)))
                return false;
            sh.texVal[s] = tex;
            sh.texValid[s] = true;
            comReplace(texVal[s], tex);
            if (tex)
                tex->Release();
        } else {
            comReplace(texVal[s], sh.texVal[s]);
        }
    }
    for (const auto &p : tssList) {
        if (dev.tssDirty[p.s] & (1ULL << p.t)) {
            tssVal[p.s][p.t] = des.tssVal[p.s][p.t];
            continue;
        }
        if (!sh.tssValid[p.s][p.t]) {
            DWORD v = 0;
            if (!rawDev || FAILED(rawDev->GetTextureStageState(
                               static_cast<DWORD>(p.s), static_cast<D3DTEXTURESTAGESTATETYPE>(p.t), &v)))
                return false;
            sh.tssVal[p.s][p.t] = v;
            sh.tssValid[p.s][p.t] = true;
        }
        tssVal[p.s][p.t] = sh.tssVal[p.s][p.t];
    }
    if (vsSet) {
        if (dev.miscDirty & TurboDevice::kMiscVS) {
            comReplace(vsVal, des.vsVal);
        } else if (!sh.vsValid) {
            IDirect3DVertexShader9 *vs = nullptr;
            if (!rawDev || FAILED(rawDev->GetVertexShader(&vs)))
                return false;
            sh.vsVal = vs;
            sh.vsValid = true;
            comReplace(vsVal, vs);
            if (vs)
                vs->Release();
        } else {
            comReplace(vsVal, sh.vsVal);
        }
    }
    if (psSet) {
        if (dev.miscDirty & TurboDevice::kMiscPS) {
            comReplace(psVal, des.psVal);
        } else if (!sh.psValid) {
            IDirect3DPixelShader9 *ps = nullptr;
            if (!rawDev || FAILED(rawDev->GetPixelShader(&ps)))
                return false;
            sh.psVal = ps;
            sh.psValid = true;
            comReplace(psVal, ps);
            if (ps)
                ps->Release();
        } else {
            comReplace(psVal, sh.psVal);
        }
    }
    if (declSet) {
        if (dev.miscDirty & TurboDevice::kMiscDecl) {
            comReplace(declVal, des.declVal);
        } else if (dev.miscDirty & TurboDevice::kMiscFVF) {
            // Pending FVF implicitly alters VertexDeclaration on inner; fall back to flush + inner Capture.
            return false;
        } else if (!sh.declValid) {
            IDirect3DVertexDeclaration9 *decl = nullptr;
            if (!rawDev || FAILED(rawDev->GetVertexDeclaration(&decl)))
                return false;
            sh.declVal = decl;
            sh.declValid = true;
            comReplace(declVal, decl);
            if (decl)
                decl->Release();
        } else {
            comReplace(declVal, sh.declVal);
        }
    }
    if (fvfSet) {
        if (dev.miscDirty & TurboDevice::kMiscFVF) {
            fvfVal = des.fvfVal;
        } else if (dev.miscDirty & TurboDevice::kMiscDecl) {
            // Pending VertexDeclaration implicitly alters FVF on inner; fall back to flush + inner Capture.
            return false;
        } else if (!sh.fvfValid) {
            DWORD v = 0;
            if (!rawDev || FAILED(rawDev->GetFVF(&v)))
                return false;
            sh.fvfVal = v;
            sh.fvfValid = true;
            fvfVal = v;
        } else {
            fvfVal = sh.fvfVal;
        }
    }
    if (indicesSet) {
        if (dev.miscDirty & TurboDevice::kMiscIndices) {
            comReplace(indicesVal, des.indicesVal);
        } else if (!sh.indicesValid) {
            IDirect3DIndexBuffer9 *ib = nullptr;
            if (!rawDev || FAILED(rawDev->GetIndices(&ib)))
                return false;
            sh.indicesVal = ib;
            sh.indicesValid = true;
            comReplace(indicesVal, ib);
            if (ib)
                ib->Release();
        } else {
            comReplace(indicesVal, sh.indicesVal);
        }
    }
    for (uint8_t i : streamList) {
        if (dev.streamDirty & static_cast<uint16_t>(1u << i)) {
            comReplace(streamVal[i].vb, des.streams[i].vb);
            streamVal[i].offset = des.streams[i].offset;
            streamVal[i].stride = des.streams[i].stride;
            continue;
        }
        if (!sh.streams[i].valid) {
            IDirect3DVertexBuffer9 *vb = nullptr;
            UINT off = 0, stride = 0;
            if (!rawDev || FAILED(rawDev->GetStreamSource(static_cast<UINT>(i), &vb, &off, &stride)))
                return false;
            sh.streams[i].vb = vb;
            sh.streams[i].offset = off;
            sh.streams[i].stride = stride;
            sh.streams[i].valid = true;
            comReplace(streamVal[i].vb, vb);
            streamVal[i].offset = off;
            streamVal[i].stride = stride;
            if (vb)
                vb->Release();
        } else {
            comReplace(streamVal[i].vb, sh.streams[i].vb);
            streamVal[i].offset = sh.streams[i].offset;
            streamVal[i].stride = sh.streams[i].stride;
        }
    }
    for (const auto &rg : vsConstFRanges) {
        for (uint16_t k = 0; k < rg.count; ++k) {
            size_t i = rg.start + k;
            if (testBit(dev.vsConstFDirty, i)) {
                std::memcpy(&vsConstF[i * 4], &des.vsConstF[i * 4], 4 * sizeof(float));
                continue;
            }
            if (!sh.vsConstFValid[i]) {
                if (!rawDev || FAILED(rawDev->GetVertexShaderConstantF(static_cast<UINT>(i), &sh.vsConstF[i * 4], 1)))
                    return false;
                sh.vsConstFValid[i] = true;
            }
            std::memcpy(&vsConstF[i * 4], &sh.vsConstF[i * 4], 4 * sizeof(float));
        }
    }
    for (const auto &rg : psConstFRanges) {
        for (uint16_t k = 0; k < rg.count; ++k) {
            size_t i = rg.start + k;
            if (testBit(dev.psConstFDirty, i)) {
                std::memcpy(&psConstF[i * 4], &des.psConstF[i * 4], 4 * sizeof(float));
                continue;
            }
            if (!sh.psConstFValid[i]) {
                if (!rawDev || FAILED(rawDev->GetPixelShaderConstantF(static_cast<UINT>(i), &sh.psConstF[i * 4], 1)))
                    return false;
                sh.psConstFValid[i] = true;
            }
            std::memcpy(&psConstF[i * 4], &sh.psConstF[i * 4], 4 * sizeof(float));
        }
    }
    for (const auto &rg : vsConstIRanges) {
        for (uint16_t k = 0; k < rg.count; ++k) {
            size_t i = rg.start + k;
            if (testBit(dev.vsConstIDirty, i)) {
                std::memcpy(&vsConstI[i * 4], &des.vsConstI[i * 4], 4 * sizeof(int));
                continue;
            }
            if (!sh.vsConstIValid[i]) {
                if (!rawDev || FAILED(rawDev->GetVertexShaderConstantI(static_cast<UINT>(i), &sh.vsConstI[i * 4], 1)))
                    return false;
                sh.vsConstIValid[i] = true;
            }
            std::memcpy(&vsConstI[i * 4], &sh.vsConstI[i * 4], 4 * sizeof(int));
        }
    }
    for (const auto &rg : psConstIRanges) {
        for (uint16_t k = 0; k < rg.count; ++k) {
            size_t i = rg.start + k;
            if (testBit(dev.psConstIDirty, i)) {
                std::memcpy(&psConstI[i * 4], &des.psConstI[i * 4], 4 * sizeof(int));
                continue;
            }
            if (!sh.psConstIValid[i]) {
                if (!rawDev || FAILED(rawDev->GetPixelShaderConstantI(static_cast<UINT>(i), &sh.psConstI[i * 4], 1)))
                    return false;
                sh.psConstIValid[i] = true;
            }
            std::memcpy(&psConstI[i * 4], &sh.psConstI[i * 4], 4 * sizeof(int));
        }
    }
    for (const auto &rg : vsConstBRanges) {
        for (uint16_t k = 0; k < rg.count; ++k) {
            size_t i = rg.start + k;
            if (testBit(dev.vsConstBDirty, i)) {
                vsConstB[i] = des.vsConstB[i];
                continue;
            }
            if (!sh.vsConstBValid[i]) {
                if (!rawDev || FAILED(rawDev->GetVertexShaderConstantB(static_cast<UINT>(i), &sh.vsConstB[i], 1)))
                    return false;
                sh.vsConstBValid[i] = true;
            }
            vsConstB[i] = sh.vsConstB[i];
        }
    }
    for (const auto &rg : psConstBRanges) {
        for (uint16_t k = 0; k < rg.count; ++k) {
            size_t i = rg.start + k;
            if (testBit(dev.psConstBDirty, i)) {
                psConstB[i] = des.psConstB[i];
                continue;
            }
            if (!sh.psConstBValid[i]) {
                if (!rawDev || FAILED(rawDev->GetPixelShaderConstantB(static_cast<UINT>(i), &sh.psConstB[i], 1)))
                    return false;
                sh.psConstBValid[i] = true;
            }
            psConstB[i] = sh.psConstB[i];
        }
    }
    return true;
}

inline TurboStateBlock::TurboStateBlock(IDirect3DStateBlock9 *sb, TurboDevice *dev, D3DSTATEBLOCKTYPE type)
    : inner(sb), device(dev), blockType(type), isCustomBlock(false), canDiffApply(false) {
    if (device)
        device->AddRef();
}

inline TurboStateBlock::TurboStateBlock(IDirect3DStateBlock9 *sb, TurboDevice *dev,
                                        std::unique_ptr<RecordedState> rec)
    : inner(sb), device(dev), blockType(D3DSBT_ALL), isCustomBlock(true),
      canDiffApply(rec && !rec->hasUntrackedState), recorded(std::move(rec)) {
    if (recorded)
        recorded->buildSparseLists();
    if (device)
        device->AddRef();
}

inline TurboStateBlock::~TurboStateBlock() {
    recorded.reset();
    if (inner)
        inner->Release();
    if (device)
        device->Release();
}

inline HRESULT STDMETHODCALLTYPE TurboStateBlock::GetDevice(IDirect3DDevice9 **ppDevice) {
    if (!ppDevice)
        return D3DERR_INVALIDCALL;
    if (!device)
        return inner->GetDevice(ppDevice);
    device->AddRef();
    *ppDevice = device;
    return S_OK;
}

inline HRESULT STDMETHODCALLTYPE TurboStateBlock::Capture() {
    if (isCustomBlock && recorded && !recorded->hasUntrackedState && device && !device->isRecording()) {
        if (device->cfg.stateFilter && device->cfg.stateBlockDiffApply) {
            if (recorded->captureFromDevice(*device)) {
                canDiffApply = true;
                device->stats.stateBlockCapturesSkipped++;
                return D3D_OK;
            }
        }
    }
    if (device)
        device->flushPending();
    HRESULT hr = inner->Capture();
    if (FAILED(hr))
        return hr;
    if (isCustomBlock && recorded) {
        if (!recorded->hasUntrackedState && device && !device->isRecording()) {
            canDiffApply = recorded->captureFromDevice(*device);
        } else {
            canDiffApply = false;
        }
    }
    return hr;
}

inline HRESULT STDMETHODCALLTYPE TurboStateBlock::Apply() {
    if (!device)
        return inner->Apply();
    if (device->isRecording()) {
        device->markUntrackedIfRecording();
        return inner->Apply();
    }

    if (device->cfg.stateFilter && device->cfg.stateBlockDiffApply && canDiffApply && recorded) {
        const RecordedState &r = *recorded;
        for (uint16_t i : r.rsList)
            device->SetRenderState(static_cast<D3DRENDERSTATETYPE>(i), r.rsVal[i]);
        for (const auto &p : r.sampList)
            device->SetSamplerState(unmapSamplerIndex(p.s), static_cast<D3DSAMPLERSTATETYPE>(p.t), r.sampVal[p.s][p.t]);
        for (uint8_t s : r.texList)
            device->SetTexture(unmapSamplerIndex(s), r.texVal[s]);
        for (const auto &p : r.tssList)
            device->SetTextureStageState(static_cast<DWORD>(p.s), static_cast<D3DTEXTURESTAGESTATETYPE>(p.t),
                                         r.tssVal[p.s][p.t]);
        if (r.vsSet)
            device->SetVertexShader(r.vsVal);
        if (r.psSet)
            device->SetPixelShader(r.psVal);
        if (r.declSet)
            device->SetVertexDeclaration(r.declVal);
        if (r.fvfSet)
            device->SetFVF(r.fvfVal);
        if (r.indicesSet)
            device->SetIndices(r.indicesVal);
        for (uint8_t i : r.streamList)
            device->SetStreamSource(static_cast<UINT>(i), r.streamVal[i].vb,
                                    r.streamVal[i].offset, r.streamVal[i].stride);
        for (const auto &rg : r.vsConstFRanges)
            device->SetVertexShaderConstantF(rg.start, &r.vsConstF[rg.start * 4], rg.count);
        for (const auto &rg : r.psConstFRanges)
            device->SetPixelShaderConstantF(rg.start, &r.psConstF[rg.start * 4], rg.count);
        for (const auto &rg : r.vsConstIRanges)
            device->SetVertexShaderConstantI(rg.start, &r.vsConstI[rg.start * 4], rg.count);
        for (const auto &rg : r.psConstIRanges)
            device->SetPixelShaderConstantI(rg.start, &r.psConstI[rg.start * 4], rg.count);
        for (const auto &rg : r.vsConstBRanges)
            device->SetVertexShaderConstantB(rg.start, &r.vsConstB[rg.start], rg.count);
        for (const auto &rg : r.psConstBRanges)
            device->SetPixelShaderConstantB(rg.start, &r.psConstB[rg.start], rg.count);

        device->stats.stateBlockDiffApplies++;
        return D3D_OK;
    }

    device->flushPending();
    HRESULT hr = inner->Apply();
    if (SUCCEEDED(hr)) {
        if (isCustomBlock && recorded) {
            recorded->invalidateMatchingShadow(device->shadow);
        } else if (blockType == D3DSBT_PIXELSTATE) {
            device->shadow.invalidatePixelState();
        } else if (blockType == D3DSBT_VERTEXSTATE) {
            device->shadow.invalidateVertexState();
        } else {
            device->shadow.invalidateAll();
        }
    }
    device->stats.stateBlockFullApplies++;
    return hr;
}

inline HRESULT STDMETHODCALLTYPE TurboDevice::QueryInterface(REFIID riid, void **ppvObject) {
    if (!ppvObject)
        return E_POINTER;
    *ppvObject = nullptr;
    if (IsEqualIID(riid, IID_IUnknown) || IsEqualIID(riid, IID_IDirect3DDevice9)) {
        *ppvObject = this;
        AddRef();
        return S_OK;
    }
    return E_NOINTERFACE;
}

inline ULONG STDMETHODCALLTYPE TurboDevice::AddRef() { return ++refs; }

inline ULONG STDMETHODCALLTYPE TurboDevice::Release() {
    ULONG n = --refs;
    if (!n)
        delete this;
    return n;
}

inline HRESULT STDMETHODCALLTYPE TurboDevice::GetDirect3D(IDirect3D9 **ppD3D9) {
    if (!ppD3D9)
        return D3DERR_INVALIDCALL;
    if (!factory)
        return inner->GetDirect3D(ppD3D9);
    factory->AddRef();
    *ppD3D9 = factory;
    return S_OK;
}

inline HRESULT STDMETHODCALLTYPE TurboDevice::Reset(D3DPRESENT_PARAMETERS *pPresentationParameters) {
    // Discard pending lazy state and release held COM refs without flushing to the lost device.
    discardPending();
    shadow.invalidateAll();
    activeRecording.reset();
    stats.resets++;
    return inner->Reset(pPresentationParameters);
}

inline HRESULT STDMETHODCALLTYPE TurboDevice::Present(const RECT *src_rect, const RECT *dst_rect,
                                                      HWND dst_window_override, const RGNDATA *dirty_region) {
    stats.frames++;
    if (onPresentCallback)
        onPresentCallback(stats);
    return inner->Present(src_rect, dst_rect, dst_window_override, dirty_region);
}

inline HRESULT STDMETHODCALLTYPE TurboDevice::SetRenderState(D3DRENDERSTATETYPE State, DWORD Value) {
    UINT idx = static_cast<UINT>(State);
    if (activeRecording) {
        if (idx < kMaxRenderStates) {
            activeRecording->rsSet[idx] = true;
            activeRecording->rsVal[idx] = Value;
        } else {
            activeRecording->hasUntrackedState = true;
        }
        return inner->SetRenderState(State, Value);
    }
    if (!cfg.stateFilter || idx >= kMaxRenderStates)
        return inner->SetRenderState(State, Value);

    stats.totalStateCalls++;
    if (cfg.lazyFlush) {
        const size_t w = idx >> 6;
        const uint64_t bit = 1ULL << (idx & 63);
        if (rsDirty[w] & bit) {
            if (desired.rsVal[idx] == Value) {
                stats.filteredStateCalls++;
                return D3D_OK;
            }
            if (shadow.rsValid[idx] && shadow.rsVal[idx] == Value) {
                rsDirty[w] &= ~bit;
                if (!anyBit(rsDirty))
                    dirtyGroups &= ~kDirtyRS;
                stats.lazyCancelledStates++;
                stats.filteredStateCalls++;
                return D3D_OK;
            }
            desired.rsVal[idx] = Value;
            return D3D_OK;
        }
        if (shadow.rsValid[idx] && shadow.rsVal[idx] == Value) {
            stats.filteredStateCalls++;
            return D3D_OK;
        }
        desired.rsVal[idx] = Value;
        rsDirty[w] |= bit;
        dirtyGroups |= kDirtyRS;
        return D3D_OK;
    }

    if (shadow.rsValid[idx] && shadow.rsVal[idx] == Value) {
        stats.filteredStateCalls++;
        return D3D_OK;
    }
    HRESULT hr = inner->SetRenderState(State, Value);
    if (SUCCEEDED(hr)) {
        shadow.rsVal[idx] = Value;
        shadow.rsValid[idx] = true;
    }
    return hr;
}

inline HRESULT STDMETHODCALLTYPE TurboDevice::SetSamplerState(DWORD Sampler, D3DSAMPLERSTATETYPE Type, DWORD Value) {
    int sIdx = mapSamplerIndex(Sampler);
    UINT tIdx = static_cast<UINT>(Type);
    if (activeRecording) {
        if (sIdx >= 0 && tIdx < kMaxSamplerStates) {
            activeRecording->sampSet[sIdx][tIdx] = true;
            activeRecording->sampVal[sIdx][tIdx] = Value;
        } else {
            activeRecording->hasUntrackedState = true;
        }
        return inner->SetSamplerState(Sampler, Type, Value);
    }
    if (!cfg.stateFilter || sIdx < 0 || tIdx >= kMaxSamplerStates)
        return inner->SetSamplerState(Sampler, Type, Value);

    stats.totalStateCalls++;
    if (cfg.lazyFlush) {
        const uint16_t tBit = static_cast<uint16_t>(1u << tIdx);
        if (sampDirty[sIdx] & tBit) {
            if (desired.sampVal[sIdx][tIdx] == Value) {
                stats.filteredStateCalls++;
                return D3D_OK;
            }
            if (shadow.sampValid[sIdx][tIdx] && shadow.sampVal[sIdx][tIdx] == Value) {
                sampDirty[sIdx] &= static_cast<uint16_t>(~tBit);
                if (!sampDirty[sIdx]) {
                    sampAnyDirty &= ~(1u << sIdx);
                    if (!sampAnyDirty)
                        dirtyGroups &= ~kDirtySamp;
                }
                stats.lazyCancelledStates++;
                stats.filteredStateCalls++;
                return D3D_OK;
            }
            desired.sampVal[sIdx][tIdx] = Value;
            return D3D_OK;
        }
        if (shadow.sampValid[sIdx][tIdx] && shadow.sampVal[sIdx][tIdx] == Value) {
            stats.filteredStateCalls++;
            return D3D_OK;
        }
        desired.sampVal[sIdx][tIdx] = Value;
        sampDirty[sIdx] |= tBit;
        sampAnyDirty |= (1u << sIdx);
        dirtyGroups |= kDirtySamp;
        return D3D_OK;
    }

    if (shadow.sampValid[sIdx][tIdx] && shadow.sampVal[sIdx][tIdx] == Value) {
        stats.filteredStateCalls++;
        return D3D_OK;
    }
    HRESULT hr = inner->SetSamplerState(Sampler, Type, Value);
    if (SUCCEEDED(hr)) {
        shadow.sampVal[sIdx][tIdx] = Value;
        shadow.sampValid[sIdx][tIdx] = true;
    }
    return hr;
}

inline HRESULT STDMETHODCALLTYPE TurboDevice::SetTextureStageState(DWORD Stage, D3DTEXTURESTAGESTATETYPE Type,
                                                                   DWORD Value) {
    UINT tIdx = static_cast<UINT>(Type);
    if (activeRecording) {
        if (Stage < kMaxTexStages && tIdx < kMaxTexStageStates) {
            activeRecording->tssSet[Stage][tIdx] = true;
            activeRecording->tssVal[Stage][tIdx] = Value;
        } else {
            activeRecording->hasUntrackedState = true;
        }
        return inner->SetTextureStageState(Stage, Type, Value);
    }
    if (!cfg.stateFilter || Stage >= kMaxTexStages || tIdx >= kMaxTexStageStates)
        return inner->SetTextureStageState(Stage, Type, Value);

    stats.totalStateCalls++;
    if (cfg.lazyFlush) {
        const uint64_t tBit = 1ULL << tIdx;
        if (tssDirty[Stage] & tBit) {
            if (desired.tssVal[Stage][tIdx] == Value) {
                stats.filteredStateCalls++;
                return D3D_OK;
            }
            if (shadow.tssValid[Stage][tIdx] && shadow.tssVal[Stage][tIdx] == Value) {
                tssDirty[Stage] &= ~tBit;
                if (!tssDirty[Stage]) {
                    tssAnyDirty &= static_cast<uint8_t>(~(1u << Stage));
                    if (!tssAnyDirty)
                        dirtyGroups &= ~kDirtyTSS;
                }
                stats.lazyCancelledStates++;
                stats.filteredStateCalls++;
                return D3D_OK;
            }
            desired.tssVal[Stage][tIdx] = Value;
            return D3D_OK;
        }
        if (shadow.tssValid[Stage][tIdx] && shadow.tssVal[Stage][tIdx] == Value) {
            stats.filteredStateCalls++;
            return D3D_OK;
        }
        desired.tssVal[Stage][tIdx] = Value;
        tssDirty[Stage] |= tBit;
        tssAnyDirty |= static_cast<uint8_t>(1u << Stage);
        dirtyGroups |= kDirtyTSS;
        return D3D_OK;
    }

    if (shadow.tssValid[Stage][tIdx] && shadow.tssVal[Stage][tIdx] == Value) {
        stats.filteredStateCalls++;
        return D3D_OK;
    }
    HRESULT hr = inner->SetTextureStageState(Stage, Type, Value);
    if (SUCCEEDED(hr)) {
        shadow.tssVal[Stage][tIdx] = Value;
        shadow.tssValid[Stage][tIdx] = true;
    }
    return hr;
}

inline HRESULT STDMETHODCALLTYPE TurboDevice::SetTexture(DWORD Stage, IDirect3DBaseTexture9 *pTexture) {
    int sIdx = mapSamplerIndex(Stage);
    if (activeRecording) {
        if (sIdx >= 0) {
            activeRecording->texSet[sIdx] = true;
            comReplace(activeRecording->texVal[sIdx], pTexture);
        } else {
            activeRecording->hasUntrackedState = true;
        }
        return inner->SetTexture(Stage, pTexture);
    }
    if (!cfg.stateFilter || sIdx < 0)
        return inner->SetTexture(Stage, pTexture);

    stats.totalStateCalls++;
    if (cfg.lazyFlush) {
        const uint32_t bit = 1u << sIdx;
        if (texDirty & bit) {
            if (desired.texVal[sIdx] == pTexture) {
                stats.filteredStateCalls++;
                return D3D_OK;
            }
            if (shadow.texValid[sIdx] && shadow.texVal[sIdx] == pTexture) {
                comReplace(desired.texVal[sIdx], static_cast<IDirect3DBaseTexture9 *>(nullptr));
                texDirty &= ~bit;
                if (!texDirty)
                    dirtyGroups &= ~kDirtyTex;
                stats.lazyCancelledStates++;
                stats.filteredStateCalls++;
                return D3D_OK;
            }
            comReplace(desired.texVal[sIdx], pTexture);
            return D3D_OK;
        }
        if (shadow.texValid[sIdx] && shadow.texVal[sIdx] == pTexture) {
            stats.filteredStateCalls++;
            return D3D_OK;
        }
        comReplace(desired.texVal[sIdx], pTexture);
        texDirty |= bit;
        dirtyGroups |= kDirtyTex;
        return D3D_OK;
    }

    if (shadow.texValid[sIdx] && shadow.texVal[sIdx] == pTexture) {
        stats.filteredStateCalls++;
        return D3D_OK;
    }
    HRESULT hr = inner->SetTexture(Stage, pTexture);
    if (SUCCEEDED(hr)) {
        shadow.texVal[sIdx] = pTexture;
        shadow.texValid[sIdx] = true;
    }
    return hr;
}

inline HRESULT STDMETHODCALLTYPE TurboDevice::SetVertexShader(IDirect3DVertexShader9 *pShader) {
    if (activeRecording) {
        activeRecording->vsSet = true;
        comReplace(activeRecording->vsVal, pShader);
        return inner->SetVertexShader(pShader);
    }
    if (!cfg.stateFilter)
        return inner->SetVertexShader(pShader);

    stats.totalStateCalls++;
    if (cfg.lazyFlush) {
        if (miscDirty & kMiscVS) {
            if (desired.vsVal == pShader) {
                stats.filteredStateCalls++;
                return D3D_OK;
            }
            if (shadow.vsValid && shadow.vsVal == pShader) {
                comReplace(desired.vsVal, static_cast<IDirect3DVertexShader9 *>(nullptr));
                miscDirty &= ~kMiscVS;
                if (!miscDirty)
                    dirtyGroups &= ~kDirtyMisc;
                stats.lazyCancelledStates++;
                stats.filteredStateCalls++;
                return D3D_OK;
            }
            comReplace(desired.vsVal, pShader);
            return D3D_OK;
        }
        if (shadow.vsValid && shadow.vsVal == pShader) {
            stats.filteredStateCalls++;
            return D3D_OK;
        }
        comReplace(desired.vsVal, pShader);
        miscDirty |= kMiscVS;
        dirtyGroups |= kDirtyMisc;
        return D3D_OK;
    }

    if (shadow.vsValid && shadow.vsVal == pShader) {
        stats.filteredStateCalls++;
        return D3D_OK;
    }
    HRESULT hr = inner->SetVertexShader(pShader);
    if (SUCCEEDED(hr)) {
        shadow.vsVal = pShader;
        shadow.vsValid = true;
    }
    return hr;
}

inline HRESULT STDMETHODCALLTYPE TurboDevice::SetPixelShader(IDirect3DPixelShader9 *pShader) {
    if (activeRecording) {
        activeRecording->psSet = true;
        comReplace(activeRecording->psVal, pShader);
        return inner->SetPixelShader(pShader);
    }
    if (!cfg.stateFilter)
        return inner->SetPixelShader(pShader);

    stats.totalStateCalls++;
    if (cfg.lazyFlush) {
        if (miscDirty & kMiscPS) {
            if (desired.psVal == pShader) {
                stats.filteredStateCalls++;
                return D3D_OK;
            }
            if (shadow.psValid && shadow.psVal == pShader) {
                comReplace(desired.psVal, static_cast<IDirect3DPixelShader9 *>(nullptr));
                miscDirty &= ~kMiscPS;
                if (!miscDirty)
                    dirtyGroups &= ~kDirtyMisc;
                stats.lazyCancelledStates++;
                stats.filteredStateCalls++;
                return D3D_OK;
            }
            comReplace(desired.psVal, pShader);
            return D3D_OK;
        }
        if (shadow.psValid && shadow.psVal == pShader) {
            stats.filteredStateCalls++;
            return D3D_OK;
        }
        comReplace(desired.psVal, pShader);
        miscDirty |= kMiscPS;
        dirtyGroups |= kDirtyMisc;
        return D3D_OK;
    }

    if (shadow.psValid && shadow.psVal == pShader) {
        stats.filteredStateCalls++;
        return D3D_OK;
    }
    HRESULT hr = inner->SetPixelShader(pShader);
    if (SUCCEEDED(hr)) {
        shadow.psVal = pShader;
        shadow.psValid = true;
    }
    return hr;
}

inline HRESULT STDMETHODCALLTYPE TurboDevice::SetVertexDeclaration(IDirect3DVertexDeclaration9 *pDecl) {
    if (activeRecording) {
        activeRecording->declSet = true;
        comReplace(activeRecording->declVal, pDecl);
        activeRecording->fvfSet = false;
        return inner->SetVertexDeclaration(pDecl);
    }
    if (!cfg.stateFilter)
        return inner->SetVertexDeclaration(pDecl);

    stats.totalStateCalls++;
    if (cfg.lazyFlush) {
        if (miscDirty & kMiscDecl) {
            if (desired.declVal == pDecl) {
                stats.filteredStateCalls++;
                return D3D_OK;
            }
            if (shadow.declValid && shadow.declVal == pDecl) {
                comReplace(desired.declVal, static_cast<IDirect3DVertexDeclaration9 *>(nullptr));
                miscDirty &= ~kMiscDecl;
                if (!miscDirty)
                    dirtyGroups &= ~kDirtyMisc;
                stats.lazyCancelledStates++;
                stats.filteredStateCalls++;
                return D3D_OK;
            }
            comReplace(desired.declVal, pDecl);
            return D3D_OK;
        }
        // D3D9 mutually excludes FVF and VertexDeclaration; cancel any pending FVF write.
        const bool hadPendingFvf = (miscDirty & kMiscFVF) != 0;
        if (hadPendingFvf)
            miscDirty &= ~kMiscFVF;
        if (shadow.declValid && shadow.declVal == pDecl) {
            if (hadPendingFvf) {
                if (!miscDirty)
                    dirtyGroups &= ~kDirtyMisc;
                stats.lazyCancelledStates++;
            }
            stats.filteredStateCalls++;
            return D3D_OK;
        }
        comReplace(desired.declVal, pDecl);
        miscDirty |= kMiscDecl;
        dirtyGroups |= kDirtyMisc;
        return D3D_OK;
    }

    if (shadow.declValid && shadow.declVal == pDecl) {
        stats.filteredStateCalls++;
        return D3D_OK;
    }
    HRESULT hr = inner->SetVertexDeclaration(pDecl);
    if (SUCCEEDED(hr)) {
        shadow.declVal = pDecl;
        shadow.declValid = true;
        // D3D9 implicitly overwrites FVF when a vertex declaration is bound.
        shadow.fvfValid = false;
    }
    return hr;
}

inline HRESULT STDMETHODCALLTYPE TurboDevice::SetFVF(DWORD FVF) {
    if (activeRecording) {
        activeRecording->fvfSet = true;
        activeRecording->fvfVal = FVF;
        activeRecording->declSet = false;
        comReplace(activeRecording->declVal, static_cast<IDirect3DVertexDeclaration9 *>(nullptr));
        return inner->SetFVF(FVF);
    }
    if (!cfg.stateFilter)
        return inner->SetFVF(FVF);

    stats.totalStateCalls++;
    if (cfg.lazyFlush) {
        if (miscDirty & kMiscFVF) {
            if (desired.fvfVal == FVF) {
                stats.filteredStateCalls++;
                return D3D_OK;
            }
            if (shadow.fvfValid && shadow.fvfVal == FVF) {
                miscDirty &= ~kMiscFVF;
                if (!miscDirty)
                    dirtyGroups &= ~kDirtyMisc;
                stats.lazyCancelledStates++;
                stats.filteredStateCalls++;
                return D3D_OK;
            }
            desired.fvfVal = FVF;
            return D3D_OK;
        }
        // D3D9 mutually excludes VertexDeclaration and FVF; cancel any pending decl write.
        const bool hadPendingDecl = (miscDirty & kMiscDecl) != 0;
        if (hadPendingDecl) {
            comReplace(desired.declVal, static_cast<IDirect3DVertexDeclaration9 *>(nullptr));
            miscDirty &= ~kMiscDecl;
        }
        if (shadow.fvfValid && shadow.fvfVal == FVF) {
            if (hadPendingDecl) {
                if (!miscDirty)
                    dirtyGroups &= ~kDirtyMisc;
                stats.lazyCancelledStates++;
            }
            stats.filteredStateCalls++;
            return D3D_OK;
        }
        desired.fvfVal = FVF;
        miscDirty |= kMiscFVF;
        dirtyGroups |= kDirtyMisc;
        return D3D_OK;
    }

    if (shadow.fvfValid && shadow.fvfVal == FVF) {
        stats.filteredStateCalls++;
        return D3D_OK;
    }
    HRESULT hr = inner->SetFVF(FVF);
    if (SUCCEEDED(hr)) {
        shadow.fvfVal = FVF;
        shadow.fvfValid = true;
        // D3D9 implicitly overwrites VertexDeclaration when FVF is set.
        shadow.declValid = false;
    }
    return hr;
}

inline HRESULT STDMETHODCALLTYPE TurboDevice::SetIndices(IDirect3DIndexBuffer9 *pIndexData) {
    if (activeRecording) {
        activeRecording->indicesSet = true;
        comReplace(activeRecording->indicesVal, pIndexData);
        return inner->SetIndices(pIndexData);
    }
    if (!cfg.stateFilter)
        return inner->SetIndices(pIndexData);

    stats.totalStateCalls++;
    if (cfg.lazyFlush) {
        if (miscDirty & kMiscIndices) {
            if (desired.indicesVal == pIndexData) {
                stats.filteredStateCalls++;
                return D3D_OK;
            }
            if (shadow.indicesValid && shadow.indicesVal == pIndexData) {
                comReplace(desired.indicesVal, static_cast<IDirect3DIndexBuffer9 *>(nullptr));
                miscDirty &= ~kMiscIndices;
                if (!miscDirty)
                    dirtyGroups &= ~kDirtyMisc;
                stats.lazyCancelledStates++;
                stats.filteredStateCalls++;
                return D3D_OK;
            }
            comReplace(desired.indicesVal, pIndexData);
            return D3D_OK;
        }
        if (shadow.indicesValid && shadow.indicesVal == pIndexData) {
            stats.filteredStateCalls++;
            return D3D_OK;
        }
        comReplace(desired.indicesVal, pIndexData);
        miscDirty |= kMiscIndices;
        dirtyGroups |= kDirtyMisc;
        return D3D_OK;
    }

    if (shadow.indicesValid && shadow.indicesVal == pIndexData) {
        stats.filteredStateCalls++;
        return D3D_OK;
    }
    HRESULT hr = inner->SetIndices(pIndexData);
    if (SUCCEEDED(hr)) {
        shadow.indicesVal = pIndexData;
        shadow.indicesValid = true;
    }
    return hr;
}

inline HRESULT STDMETHODCALLTYPE TurboDevice::SetStreamSource(UINT StreamNumber, IDirect3DVertexBuffer9 *pStreamData,
                                                              UINT OffsetInBytes, UINT Stride) {
    if (activeRecording) {
        if (StreamNumber < kMaxStreams) {
            activeRecording->streamSet[StreamNumber] = true;
            comReplace(activeRecording->streamVal[StreamNumber].vb, pStreamData);
            activeRecording->streamVal[StreamNumber].offset = OffsetInBytes;
            activeRecording->streamVal[StreamNumber].stride = Stride;
        } else {
            activeRecording->hasUntrackedState = true;
        }
        return inner->SetStreamSource(StreamNumber, pStreamData, OffsetInBytes, Stride);
    }
    if (!cfg.stateFilter || StreamNumber >= kMaxStreams)
        return inner->SetStreamSource(StreamNumber, pStreamData, OffsetInBytes, Stride);

    stats.totalStateCalls++;
    auto &slot = shadow.streams[StreamNumber];
    if (cfg.lazyFlush) {
        const uint16_t bit = static_cast<uint16_t>(1u << StreamNumber);
        auto &des = desired.streams[StreamNumber];
        if (streamDirty & bit) {
            if (des.vb == pStreamData && des.offset == OffsetInBytes && des.stride == Stride) {
                stats.filteredStateCalls++;
                return D3D_OK;
            }
            if (slot.valid && slot.vb == pStreamData && slot.offset == OffsetInBytes && slot.stride == Stride) {
                comReplace(des.vb, static_cast<IDirect3DVertexBuffer9 *>(nullptr));
                streamDirty &= static_cast<uint16_t>(~bit);
                if (!streamDirty)
                    dirtyGroups &= ~kDirtyStream;
                stats.lazyCancelledStates++;
                stats.filteredStateCalls++;
                return D3D_OK;
            }
            comReplace(des.vb, pStreamData);
            des.offset = OffsetInBytes;
            des.stride = Stride;
            return D3D_OK;
        }
        if (slot.valid && slot.vb == pStreamData && slot.offset == OffsetInBytes && slot.stride == Stride) {
            stats.filteredStateCalls++;
            return D3D_OK;
        }
        comReplace(des.vb, pStreamData);
        des.offset = OffsetInBytes;
        des.stride = Stride;
        streamDirty |= bit;
        dirtyGroups |= kDirtyStream;
        return D3D_OK;
    }

    if (slot.valid && slot.vb == pStreamData && slot.offset == OffsetInBytes && slot.stride == Stride) {
        stats.filteredStateCalls++;
        return D3D_OK;
    }
    HRESULT hr = inner->SetStreamSource(StreamNumber, pStreamData, OffsetInBytes, Stride);
    if (SUCCEEDED(hr)) {
        slot.vb = pStreamData;
        slot.offset = OffsetInBytes;
        slot.stride = Stride;
        slot.valid = true;
    }
    return hr;
}

inline HRESULT STDMETHODCALLTYPE TurboDevice::SetVertexShaderConstantF(UINT reg_idx, const float *data, UINT count) {
    return filterConstants<float, 4, kMaxVsConstF>(
        reg_idx, data, count, shadow.vsConstF, shadow.vsConstFValid,
        desired.vsConstF, vsConstFDirty, kDirtyVsConstF,
        activeRecording ? &activeRecording->vsConstFSet : nullptr,
        activeRecording ? &activeRecording->vsConstF : nullptr,
        [&](UINT s, const float *d, UINT c) { return inner->SetVertexShaderConstantF(s, d, c); });
}

inline HRESULT STDMETHODCALLTYPE TurboDevice::SetPixelShaderConstantF(UINT reg_idx, const float *data, UINT count) {
    return filterConstants<float, 4, kMaxPsConstF>(
        reg_idx, data, count, shadow.psConstF, shadow.psConstFValid,
        desired.psConstF, psConstFDirty, kDirtyPsConstF,
        activeRecording ? &activeRecording->psConstFSet : nullptr,
        activeRecording ? &activeRecording->psConstF : nullptr,
        [&](UINT s, const float *d, UINT c) { return inner->SetPixelShaderConstantF(s, d, c); });
}

inline HRESULT STDMETHODCALLTYPE TurboDevice::SetVertexShaderConstantI(UINT reg_idx, const int *data, UINT count) {
    return filterConstants<int, 4, kMaxConstI>(
        reg_idx, data, count, shadow.vsConstI, shadow.vsConstIValid,
        desired.vsConstI, vsConstIDirty, kDirtyVsConstI,
        activeRecording ? &activeRecording->vsConstISet : nullptr,
        activeRecording ? &activeRecording->vsConstI : nullptr,
        [&](UINT s, const int *d, UINT c) { return inner->SetVertexShaderConstantI(s, d, c); });
}

inline HRESULT STDMETHODCALLTYPE TurboDevice::SetPixelShaderConstantI(UINT reg_idx, const int *data, UINT count) {
    return filterConstants<int, 4, kMaxConstI>(
        reg_idx, data, count, shadow.psConstI, shadow.psConstIValid,
        desired.psConstI, psConstIDirty, kDirtyPsConstI,
        activeRecording ? &activeRecording->psConstISet : nullptr,
        activeRecording ? &activeRecording->psConstI : nullptr,
        [&](UINT s, const int *d, UINT c) { return inner->SetPixelShaderConstantI(s, d, c); });
}

inline HRESULT STDMETHODCALLTYPE TurboDevice::SetVertexShaderConstantB(UINT reg_idx, const WINBOOL *data, UINT count) {
    return filterConstants<WINBOOL, 1, kMaxConstB>(
        reg_idx, data, count, shadow.vsConstB, shadow.vsConstBValid,
        desired.vsConstB, vsConstBDirty, kDirtyVsConstB,
        activeRecording ? &activeRecording->vsConstBSet : nullptr,
        activeRecording ? &activeRecording->vsConstB : nullptr,
        [&](UINT s, const WINBOOL *d, UINT c) { return inner->SetVertexShaderConstantB(s, d, c); });
}

inline HRESULT STDMETHODCALLTYPE TurboDevice::SetPixelShaderConstantB(UINT reg_idx, const WINBOOL *data, UINT count) {
    return filterConstants<WINBOOL, 1, kMaxConstB>(
        reg_idx, data, count, shadow.psConstB, shadow.psConstBValid,
        desired.psConstB, psConstBDirty, kDirtyPsConstB,
        activeRecording ? &activeRecording->psConstBSet : nullptr,
        activeRecording ? &activeRecording->psConstB : nullptr,
        [&](UINT s, const WINBOOL *d, UINT c) { return inner->SetPixelShaderConstantB(s, d, c); });
}

inline HRESULT STDMETHODCALLTYPE TurboDevice::CreateStateBlock(D3DSTATEBLOCKTYPE Type, IDirect3DStateBlock9 **ppSB) {
    if (!ppSB)
        return D3DERR_INVALIDCALL;
    flushPending();
    if (!cfg.stateFilter || !cfg.stateBlockWrap)
        return inner->CreateStateBlock(Type, ppSB);

    IDirect3DStateBlock9 *raw = nullptr;
    HRESULT hr = inner->CreateStateBlock(Type, &raw);
    if (FAILED(hr) || !raw) {
        *ppSB = raw;
        return hr;
    }
    auto *wrapped = new (std::nothrow) TurboStateBlock(raw, this, Type);
    if (!wrapped) {
        raw->Release();
        *ppSB = nullptr;
        return E_OUTOFMEMORY;
    }
    *ppSB = wrapped;
    return hr;
}

inline HRESULT STDMETHODCALLTYPE TurboDevice::BeginStateBlock() {
    HRESULT hr = inner->BeginStateBlock();
    if (SUCCEEDED(hr) && cfg.stateFilter && cfg.stateBlockWrap) {
        activeRecording = std::make_unique<RecordedState>();
    }
    return hr;
}

inline HRESULT STDMETHODCALLTYPE TurboDevice::EndStateBlock(IDirect3DStateBlock9 **ppSB) {
    if (!ppSB)
        return D3DERR_INVALIDCALL;
    auto rec = std::move(activeRecording);
    IDirect3DStateBlock9 *raw = nullptr;
    HRESULT hr = inner->EndStateBlock(&raw);
    if (FAILED(hr) || !raw) {
        *ppSB = raw;
        return hr;
    }
    if (!cfg.stateFilter || !cfg.stateBlockWrap) {
        *ppSB = raw;
        return hr;
    }
    auto *wrapped = new (std::nothrow) TurboStateBlock(raw, this, std::move(rec));
    if (!wrapped) {
        raw->Release();
        *ppSB = nullptr;
        return E_OUTOFMEMORY;
    }
    *ppSB = wrapped;
    return hr;
}

inline HRESULT STDMETHODCALLTYPE TurboDevice::DrawPrimitiveUP(D3DPRIMITIVETYPE primitive_type, UINT primitive_count,
                                                              const void *data, UINT stride) {
    flushPending(true);
    HRESULT hr = inner->DrawPrimitiveUP(primitive_type, primitive_count, data, stride);
    // D3D9 clears stream source 0 after DrawPrimitiveUP.
    shadow.streams[0].valid = false;
    return hr;
}

inline HRESULT STDMETHODCALLTYPE TurboDevice::DrawIndexedPrimitiveUP(D3DPRIMITIVETYPE primitive_type,
                                                                     UINT min_vertex_idx, UINT vertex_count,
                                                                     UINT primitive_count, const void *index_data,
                                                                     D3DFORMAT index_format, const void *data,
                                                                     UINT stride) {
    flushPending(true);
    HRESULT hr = inner->DrawIndexedPrimitiveUP(primitive_type, min_vertex_idx, vertex_count, primitive_count,
                                               index_data, index_format, data, stride);
    // D3D9 clears stream source 0 and index buffer after DrawIndexedPrimitiveUP.
    shadow.streams[0].valid = false;
    shadow.indicesValid = false;
    return hr;
}

inline HRESULT STDMETHODCALLTYPE TurboDevice::GetRenderState(D3DRENDERSTATETYPE State, DWORD *pValue) {
    if (!pValue)
        return D3DERR_INVALIDCALL;
    const size_t idx = static_cast<size_t>(State);
    if (cfg.stateFilter && !isRecording() && idx < kMaxRenderStates) {
        if (testBit(rsDirty, idx)) {
            *pValue = desired.rsVal[idx];
            stats.shadowGetHits++;
            return D3D_OK;
        }
        if (shadow.rsValid[idx]) {
            *pValue = shadow.rsVal[idx];
            stats.shadowGetHits++;
            return D3D_OK;
        }
        HRESULT hr = inner->GetRenderState(State, pValue);
        if (SUCCEEDED(hr)) {
            shadow.rsVal[idx] = *pValue;
            shadow.rsValid[idx] = true;
        }
        return hr;
    }
    return inner->GetRenderState(State, pValue);
}

inline HRESULT STDMETHODCALLTYPE TurboDevice::GetSamplerState(DWORD Sampler, D3DSAMPLERSTATETYPE Type, DWORD *pValue) {
    if (!pValue)
        return D3DERR_INVALIDCALL;
    const int sIdx = mapSamplerIndex(Sampler);
    const size_t tIdx = static_cast<size_t>(Type);
    if (cfg.stateFilter && !isRecording() && sIdx >= 0 && tIdx < kMaxSamplerStates) {
        if (sampDirty[sIdx] & (1u << tIdx)) {
            *pValue = desired.sampVal[sIdx][tIdx];
            stats.shadowGetHits++;
            return D3D_OK;
        }
        if (shadow.sampValid[sIdx][tIdx]) {
            *pValue = shadow.sampVal[sIdx][tIdx];
            stats.shadowGetHits++;
            return D3D_OK;
        }
        HRESULT hr = inner->GetSamplerState(Sampler, Type, pValue);
        if (SUCCEEDED(hr)) {
            shadow.sampVal[sIdx][tIdx] = *pValue;
            shadow.sampValid[sIdx][tIdx] = true;
        }
        return hr;
    }
    return inner->GetSamplerState(Sampler, Type, pValue);
}

inline HRESULT STDMETHODCALLTYPE TurboDevice::GetTextureStageState(DWORD Stage, D3DTEXTURESTAGESTATETYPE Type,
                                                                   DWORD *pValue) {
    if (!pValue)
        return D3DERR_INVALIDCALL;
    const size_t sIdx = static_cast<size_t>(Stage);
    const size_t tIdx = static_cast<size_t>(Type);
    if (cfg.stateFilter && !isRecording() && sIdx < kMaxTexStages && tIdx < kMaxTexStageStates) {
        if (tssDirty[sIdx] & (1ULL << tIdx)) {
            *pValue = desired.tssVal[sIdx][tIdx];
            stats.shadowGetHits++;
            return D3D_OK;
        }
        if (shadow.tssValid[sIdx][tIdx]) {
            *pValue = shadow.tssVal[sIdx][tIdx];
            stats.shadowGetHits++;
            return D3D_OK;
        }
        HRESULT hr = inner->GetTextureStageState(Stage, Type, pValue);
        if (SUCCEEDED(hr)) {
            shadow.tssVal[sIdx][tIdx] = *pValue;
            shadow.tssValid[sIdx][tIdx] = true;
        }
        return hr;
    }
    return inner->GetTextureStageState(Stage, Type, pValue);
}

inline HRESULT STDMETHODCALLTYPE TurboDevice::GetTexture(DWORD Stage, IDirect3DBaseTexture9 **ppTexture) {
    if (!ppTexture)
        return D3DERR_INVALIDCALL;
    const int sIdx = mapSamplerIndex(Stage);
    if (cfg.stateFilter && !isRecording() && sIdx >= 0) {
        if (texDirty & (1u << sIdx)) {
            IDirect3DBaseTexture9 *t = desired.texVal[sIdx];
            if (t)
                t->AddRef();
            *ppTexture = t;
            stats.shadowGetHits++;
            return D3D_OK;
        }
        if (shadow.texValid[sIdx]) {
            IDirect3DBaseTexture9 *t = shadow.texVal[sIdx];
            if (t)
                t->AddRef();
            *ppTexture = t;
            stats.shadowGetHits++;
            return D3D_OK;
        }
        HRESULT hr = inner->GetTexture(Stage, ppTexture);
        if (SUCCEEDED(hr)) {
            shadow.texVal[sIdx] = *ppTexture;
            shadow.texValid[sIdx] = true;
        }
        return hr;
    }
    return inner->GetTexture(Stage, ppTexture);
}

inline HRESULT STDMETHODCALLTYPE TurboDevice::GetVertexDeclaration(IDirect3DVertexDeclaration9 **ppDecl) {
    if (!ppDecl)
        return D3DERR_INVALIDCALL;
    if (cfg.stateFilter && !isRecording()) {
        if (miscDirty & kMiscDecl) {
            IDirect3DVertexDeclaration9 *d = desired.declVal;
            if (d)
                d->AddRef();
            *ppDecl = d;
            stats.shadowGetHits++;
            return D3D_OK;
        }
        if (miscDirty & kMiscFVF) {
            // Setting FVF mutates the implicit VertexDeclaration inside D3D9.
            flushPending();
            return inner->GetVertexDeclaration(ppDecl);
        }
        if (shadow.declValid) {
            IDirect3DVertexDeclaration9 *d = shadow.declVal;
            if (d)
                d->AddRef();
            *ppDecl = d;
            stats.shadowGetHits++;
            return D3D_OK;
        }
        HRESULT hr = inner->GetVertexDeclaration(ppDecl);
        if (SUCCEEDED(hr)) {
            shadow.declVal = *ppDecl;
            shadow.declValid = true;
        }
        return hr;
    }
    return inner->GetVertexDeclaration(ppDecl);
}

inline HRESULT STDMETHODCALLTYPE TurboDevice::GetFVF(DWORD *pFVF) {
    if (!pFVF)
        return D3DERR_INVALIDCALL;
    if (cfg.stateFilter && !isRecording()) {
        if (miscDirty & kMiscFVF) {
            *pFVF = desired.fvfVal;
            stats.shadowGetHits++;
            return D3D_OK;
        }
        if (miscDirty & kMiscDecl) {
            // Setting a VertexDeclaration mutates the implicit FVF inside D3D9.
            flushPending();
            return inner->GetFVF(pFVF);
        }
        if (shadow.fvfValid) {
            *pFVF = shadow.fvfVal;
            stats.shadowGetHits++;
            return D3D_OK;
        }
        HRESULT hr = inner->GetFVF(pFVF);
        if (SUCCEEDED(hr)) {
            shadow.fvfVal = *pFVF;
            shadow.fvfValid = true;
        }
        return hr;
    }
    return inner->GetFVF(pFVF);
}

inline HRESULT STDMETHODCALLTYPE TurboDevice::GetVertexShader(IDirect3DVertexShader9 **ppShader) {
    if (!ppShader)
        return D3DERR_INVALIDCALL;
    if (cfg.stateFilter && !isRecording()) {
        if (miscDirty & kMiscVS) {
            IDirect3DVertexShader9 *s = desired.vsVal;
            if (s)
                s->AddRef();
            *ppShader = s;
            stats.shadowGetHits++;
            return D3D_OK;
        }
        if (shadow.vsValid) {
            IDirect3DVertexShader9 *s = shadow.vsVal;
            if (s)
                s->AddRef();
            *ppShader = s;
            stats.shadowGetHits++;
            return D3D_OK;
        }
        HRESULT hr = inner->GetVertexShader(ppShader);
        if (SUCCEEDED(hr)) {
            shadow.vsVal = *ppShader;
            shadow.vsValid = true;
        }
        return hr;
    }
    return inner->GetVertexShader(ppShader);
}

inline HRESULT STDMETHODCALLTYPE TurboDevice::GetPixelShader(IDirect3DPixelShader9 **ppShader) {
    if (!ppShader)
        return D3DERR_INVALIDCALL;
    if (cfg.stateFilter && !isRecording()) {
        if (miscDirty & kMiscPS) {
            IDirect3DPixelShader9 *s = desired.psVal;
            if (s)
                s->AddRef();
            *ppShader = s;
            stats.shadowGetHits++;
            return D3D_OK;
        }
        if (shadow.psValid) {
            IDirect3DPixelShader9 *s = shadow.psVal;
            if (s)
                s->AddRef();
            *ppShader = s;
            stats.shadowGetHits++;
            return D3D_OK;
        }
        HRESULT hr = inner->GetPixelShader(ppShader);
        if (SUCCEEDED(hr)) {
            shadow.psVal = *ppShader;
            shadow.psValid = true;
        }
        return hr;
    }
    return inner->GetPixelShader(ppShader);
}

inline HRESULT STDMETHODCALLTYPE TurboDevice::GetIndices(IDirect3DIndexBuffer9 **ppIndexData) {
    if (!ppIndexData)
        return D3DERR_INVALIDCALL;
    if (cfg.stateFilter && !isRecording()) {
        if (miscDirty & kMiscIndices) {
            IDirect3DIndexBuffer9 *ib = desired.indicesVal;
            if (ib)
                ib->AddRef();
            *ppIndexData = ib;
            stats.shadowGetHits++;
            return D3D_OK;
        }
        if (shadow.indicesValid) {
            IDirect3DIndexBuffer9 *ib = shadow.indicesVal;
            if (ib)
                ib->AddRef();
            *ppIndexData = ib;
            stats.shadowGetHits++;
            return D3D_OK;
        }
        HRESULT hr = inner->GetIndices(ppIndexData);
        if (SUCCEEDED(hr)) {
            shadow.indicesVal = *ppIndexData;
            shadow.indicesValid = true;
        }
        return hr;
    }
    return inner->GetIndices(ppIndexData);
}

inline HRESULT STDMETHODCALLTYPE TurboDevice::GetStreamSource(UINT StreamNumber, IDirect3DVertexBuffer9 **ppStreamData,
                                                              UINT *OffsetInBytes, UINT *pStride) {
    if (!ppStreamData)
        return D3DERR_INVALIDCALL;
    if (cfg.stateFilter && !isRecording() && StreamNumber < kMaxStreams) {
        if (streamDirty & (1u << StreamNumber)) {
            const StreamBinding &sb = desired.streams[StreamNumber];
            if (sb.vb)
                sb.vb->AddRef();
            *ppStreamData = sb.vb;
            if (OffsetInBytes)
                *OffsetInBytes = sb.offset;
            if (pStride)
                *pStride = sb.stride;
            stats.shadowGetHits++;
            return D3D_OK;
        }
        if (shadow.streams[StreamNumber].valid) {
            const StreamBinding &sb = shadow.streams[StreamNumber];
            if (sb.vb)
                sb.vb->AddRef();
            *ppStreamData = sb.vb;
            if (OffsetInBytes)
                *OffsetInBytes = sb.offset;
            if (pStride)
                *pStride = sb.stride;
            stats.shadowGetHits++;
            return D3D_OK;
        }
        UINT off = 0, str = 0;
        HRESULT hr = inner->GetStreamSource(StreamNumber, ppStreamData, &off, &str);
        if (SUCCEEDED(hr)) {
            shadow.streams[StreamNumber] = {*ppStreamData, off, str, true};
            if (OffsetInBytes)
                *OffsetInBytes = off;
            if (pStride)
                *pStride = str;
        }
        return hr;
    }
    return inner->GetStreamSource(StreamNumber, ppStreamData, OffsetInBytes, pStride);
}

inline HRESULT STDMETHODCALLTYPE TurboDevice::GetVertexShaderConstantF(UINT StartRegister, float *pConstantData,
                                                                       UINT Vector4fCount) {
    if (!pConstantData || Vector4fCount == 0)
        return inner->GetVertexShaderConstantF(StartRegister, pConstantData, Vector4fCount);
    if (cfg.stateFilter && cfg.stateFilterConstants && !isRecording() &&
        StartRegister < kMaxVsConstF && Vector4fCount <= kMaxVsConstF - StartRegister) {
        bool allKnown = true;
        bool anyDirty = false;
        for (UINT i = 0; i < Vector4fCount; ++i) {
            const size_t r = StartRegister + i;
            if (testBit(vsConstFDirty, r)) {
                anyDirty = true;
            } else if (!shadow.vsConstFValid[r]) {
                allKnown = false;
            }
        }
        if (allKnown) {
            for (UINT i = 0; i < Vector4fCount; ++i) {
                const size_t r = StartRegister + i;
                const float *src = testBit(vsConstFDirty, r) ? &desired.vsConstF[r * 4] : &shadow.vsConstF[r * 4];
                std::memcpy(pConstantData + i * 4, src, sizeof(float) * 4);
            }
            stats.shadowGetHits++;
            return D3D_OK;
        }
        if (anyDirty)
            flushPending();
    }
    return inner->GetVertexShaderConstantF(StartRegister, pConstantData, Vector4fCount);
}

inline HRESULT STDMETHODCALLTYPE TurboDevice::GetPixelShaderConstantF(UINT StartRegister, float *pConstantData,
                                                                      UINT Vector4fCount) {
    if (!pConstantData || Vector4fCount == 0)
        return inner->GetPixelShaderConstantF(StartRegister, pConstantData, Vector4fCount);
    if (cfg.stateFilter && cfg.stateFilterConstants && !isRecording() &&
        StartRegister < kMaxPsConstF && Vector4fCount <= kMaxPsConstF - StartRegister) {
        bool allKnown = true;
        bool anyDirty = false;
        for (UINT i = 0; i < Vector4fCount; ++i) {
            const size_t r = StartRegister + i;
            if (testBit(psConstFDirty, r)) {
                anyDirty = true;
            } else if (!shadow.psConstFValid[r]) {
                allKnown = false;
            }
        }
        if (allKnown) {
            for (UINT i = 0; i < Vector4fCount; ++i) {
                const size_t r = StartRegister + i;
                const float *src = testBit(psConstFDirty, r) ? &desired.psConstF[r * 4] : &shadow.psConstF[r * 4];
                std::memcpy(pConstantData + i * 4, src, sizeof(float) * 4);
            }
            stats.shadowGetHits++;
            return D3D_OK;
        }
        if (anyDirty)
            flushPending();
    }
    return inner->GetPixelShaderConstantF(StartRegister, pConstantData, Vector4fCount);
}

inline HRESULT STDMETHODCALLTYPE TurboDevice::GetVertexShaderConstantI(UINT StartRegister, int *pConstantData,
                                                                       UINT Vector4iCount) {
    if (!pConstantData || Vector4iCount == 0)
        return inner->GetVertexShaderConstantI(StartRegister, pConstantData, Vector4iCount);
    if (cfg.stateFilter && cfg.stateFilterConstants && !isRecording() &&
        StartRegister < kMaxConstI && Vector4iCount <= kMaxConstI - StartRegister) {
        bool allKnown = true;
        bool anyDirty = false;
        for (UINT i = 0; i < Vector4iCount; ++i) {
            const size_t r = StartRegister + i;
            if (vsConstIDirty & (1u << r))
                anyDirty = true;
            else if (!shadow.vsConstIValid[r])
                allKnown = false;
        }
        if (allKnown) {
            for (UINT i = 0; i < Vector4iCount; ++i) {
                const size_t r = StartRegister + i;
                const int *src = (vsConstIDirty & (1u << r)) ? &desired.vsConstI[r * 4] : &shadow.vsConstI[r * 4];
                std::memcpy(pConstantData + i * 4, src, sizeof(int) * 4);
            }
            stats.shadowGetHits++;
            return D3D_OK;
        }
        if (anyDirty)
            flushPending();
    }
    return inner->GetVertexShaderConstantI(StartRegister, pConstantData, Vector4iCount);
}

inline HRESULT STDMETHODCALLTYPE TurboDevice::GetPixelShaderConstantI(UINT StartRegister, int *pConstantData,
                                                                      UINT Vector4iCount) {
    if (!pConstantData || Vector4iCount == 0)
        return inner->GetPixelShaderConstantI(StartRegister, pConstantData, Vector4iCount);
    if (cfg.stateFilter && cfg.stateFilterConstants && !isRecording() &&
        StartRegister < kMaxConstI && Vector4iCount <= kMaxConstI - StartRegister) {
        bool allKnown = true;
        bool anyDirty = false;
        for (UINT i = 0; i < Vector4iCount; ++i) {
            const size_t r = StartRegister + i;
            if (psConstIDirty & (1u << r))
                anyDirty = true;
            else if (!shadow.psConstIValid[r])
                allKnown = false;
        }
        if (allKnown) {
            for (UINT i = 0; i < Vector4iCount; ++i) {
                const size_t r = StartRegister + i;
                const int *src = (psConstIDirty & (1u << r)) ? &desired.psConstI[r * 4] : &shadow.psConstI[r * 4];
                std::memcpy(pConstantData + i * 4, src, sizeof(int) * 4);
            }
            stats.shadowGetHits++;
            return D3D_OK;
        }
        if (anyDirty)
            flushPending();
    }
    return inner->GetPixelShaderConstantI(StartRegister, pConstantData, Vector4iCount);
}

inline HRESULT STDMETHODCALLTYPE TurboDevice::GetVertexShaderConstantB(UINT StartRegister, WINBOOL *pConstantData,
                                                                       UINT BoolCount) {
    if (!pConstantData || BoolCount == 0)
        return inner->GetVertexShaderConstantB(StartRegister, pConstantData, BoolCount);
    if (cfg.stateFilter && cfg.stateFilterConstants && !isRecording() &&
        StartRegister < kMaxConstB && BoolCount <= kMaxConstB - StartRegister) {
        bool allKnown = true;
        bool anyDirty = false;
        for (UINT i = 0; i < BoolCount; ++i) {
            const size_t r = StartRegister + i;
            if (vsConstBDirty & (1u << r))
                anyDirty = true;
            else if (!shadow.vsConstBValid[r])
                allKnown = false;
        }
        if (allKnown) {
            for (UINT i = 0; i < BoolCount; ++i) {
                const size_t r = StartRegister + i;
                pConstantData[i] = (vsConstBDirty & (1u << r)) ? desired.vsConstB[r] : shadow.vsConstB[r];
            }
            stats.shadowGetHits++;
            return D3D_OK;
        }
        if (anyDirty)
            flushPending();
    }
    return inner->GetVertexShaderConstantB(StartRegister, pConstantData, BoolCount);
}

inline HRESULT STDMETHODCALLTYPE TurboDevice::GetPixelShaderConstantB(UINT StartRegister, WINBOOL *pConstantData,
                                                                      UINT BoolCount) {
    if (!pConstantData || BoolCount == 0)
        return inner->GetPixelShaderConstantB(StartRegister, pConstantData, BoolCount);
    if (cfg.stateFilter && cfg.stateFilterConstants && !isRecording() &&
        StartRegister < kMaxConstB && BoolCount <= kMaxConstB - StartRegister) {
        bool allKnown = true;
        bool anyDirty = false;
        for (UINT i = 0; i < BoolCount; ++i) {
            const size_t r = StartRegister + i;
            if (psConstBDirty & (1u << r))
                anyDirty = true;
            else if (!shadow.psConstBValid[r])
                allKnown = false;
        }
        if (allKnown) {
            for (UINT i = 0; i < BoolCount; ++i) {
                const size_t r = StartRegister + i;
                pConstantData[i] = (psConstBDirty & (1u << r)) ? desired.psConstB[r] : shadow.psConstB[r];
            }
            stats.shadowGetHits++;
            return D3D_OK;
        }
        if (anyDirty)
            flushPending();
    }
    return inner->GetPixelShaderConstantB(StartRegister, pConstantData, BoolCount);
}

} // namespace mmd_turbo
