#include <windows.h>
#include <d3d9.h>
#include <atomic>
#include <cstdio>
#include <filesystem>
#include <mutex>
#include <new>
#include <string>

#include "anim_tex_accel.h"
#include "config.h"
#include "d3d9_state_filter.h"

namespace {

using namespace mmd_turbo;

HMODULE g_selfModule = nullptr;
std::atomic<HMODULE> g_injectedNextD3D9{nullptr};

#define MMD_D3D9_PLUGIN_ABI_VERSION 1u

struct MmdD3D9PluginInfo {
    uint32_t structSize;
    uint32_t abiVersion;
    int32_t  priority;
    uint32_t flags;
    const char *name;
    const char *version;
};

const Config &getConfig() {
    static const Config cfg = loadConfig(g_selfModule);
    return cfg;
}

bool isSamePath(const std::filesystem::path &a, const std::filesystem::path &b) {
    std::error_code ec;
    return !a.empty() && !b.empty() && std::filesystem::equivalent(a, b, ec) && !ec;
}

std::filesystem::path getModulePath(HMODULE mod) {
    wchar_t buf[32768];
    DWORD len = GetModuleFileNameW(mod, buf, 32768);
    if (!len)
        return {};
    return std::filesystem::path(std::wstring(buf, len));
}

HMODULE loadSystemD3D9() {
    wchar_t sysDir[MAX_PATH] = {};
    if (!GetSystemDirectoryW(sysDir, MAX_PATH))
        return nullptr;
    return LoadLibraryW((std::filesystem::path(sysDir) / L"d3d9.dll").c_str());
}

HMODULE getBackendModule() {
    if (HMODULE injected = g_injectedNextD3D9.load(std::memory_order_acquire))
        return injected;
    static HMODULE mod = []() -> HMODULE {
        namespace fs = std::filesystem;
        const Config &cfg = getConfig();
        const fs::path selfPath = g_selfModule ? getModulePath(g_selfModule) : fs::path{};

        if (!cfg.nextD3D9.empty()) {
            fs::path req(cfg.nextD3D9);
            fs::path candidates[3];
            size_t count = 0;
            if (req.is_absolute()) {
                candidates[count++] = req;
            } else {
                if (g_selfModule)
                    candidates[count++] = getModuleDir(g_selfModule) / req;
                candidates[count++] = getExeDir() / req;
                candidates[count++] = req;
            }
            for (size_t i = 0; i < count; ++i) {
                std::error_code ec;
                if (!fs::exists(candidates[i], ec) || ec)
                    continue;
                if (isSamePath(candidates[i], selfPath))
                    continue;
                HMODULE next = LoadLibraryW(candidates[i].c_str());
                if (next && next != g_selfModule)
                    return next;
            }
        }
        return loadSystemD3D9();
    }();
    return mod;
}

void ensureAnimHooks() {
    const Config &cfg = getConfig();
    if (!cfg.enable || !cfg.animTextureAccel)
        return;
    static std::once_flag initOnce;
    std::call_once(initOnce, [&]() {
        AnimTexAccel::instance().configure(true, static_cast<size_t>(cfg.animCacheMaxMB), cfg.animPrefetchFrames);
    });
    AnimTexAccel::instance().tryHookModule(L"MMEffect.dll");
}

void logStatsIfDue(const StateFilterStats &st) {
    const Config &cfg = getConfig();
    if (!cfg.statsLog || cfg.statsIntervalFrames <= 0)
        return;
    if (st.frames == 0 || (st.frames % static_cast<uint64_t>(cfg.statsIntervalFrames)) != 0)
        return;

    const AnimTexStats at = AnimTexAccel::instance().getStats();
    const double statePct =
        st.totalStateCalls ? (100.0 * static_cast<double>(st.filteredStateCalls) / static_cast<double>(st.totalStateCalls))
                           : 0.0;
    const double regPct =
        st.totalConstRegs ? (100.0 * static_cast<double>(st.savedConstRegs) / static_cast<double>(st.totalConstRegs)) : 0.0;
    const uint64_t animTotal = at.cacheHits + at.cacheMisses;
    const double animPct =
        animTotal ? (100.0 * static_cast<double>(at.cacheHits) / static_cast<double>(animTotal)) : 0.0;

    std::filesystem::path logPath = getExeDir() / L"MMD_Turbo_stats.log";
    FILE *f = _wfopen(logPath.c_str(), L"a");
    if (!f)
        return;
    std::fprintf(
        f,
        "[frame=%llu] state=%llu/%llu (%.1f%%) constRegs=%llu/%llu (%.1f%%) "
        "lazyCancel=%llu/%llu lazyFlush=%llu/%llu(%llu) getHit=%llu fl(d/o)=%llu/%llu texUp=%llu(%lluus) "
        "sbDiff=%llu sbFull=%llu sbCapSkip=%llu resets=%llu | "
        "animHit=%llu/%llu (%.1f%%) prefetch=%llu skipSel=%llu skipLoad=%llu lockCopy=%llu pool=%llu "
        "us(h/l/hit/miss)=%llu/%llu/%llu/%llu fb=%llu(0x%llx) evict=%llu cache=%.1fMB(%llu) iat=%llu\n",
        static_cast<unsigned long long>(st.frames), static_cast<unsigned long long>(st.filteredStateCalls),
        static_cast<unsigned long long>(st.totalStateCalls), statePct, static_cast<unsigned long long>(st.savedConstRegs),
        static_cast<unsigned long long>(st.totalConstRegs), regPct,
        static_cast<unsigned long long>(st.lazyCancelledStates),
        static_cast<unsigned long long>(st.lazyCancelledConsts),
        static_cast<unsigned long long>(st.lazyFlushedStates),
        static_cast<unsigned long long>(st.lazyFlushedConsts),
        static_cast<unsigned long long>(st.lazyFlushCalls),
        static_cast<unsigned long long>(st.shadowGetHits),
        static_cast<unsigned long long>(st.flushByDraw),
        static_cast<unsigned long long>(st.flushByOther),
        static_cast<unsigned long long>(st.texUpdateCalls),
        static_cast<unsigned long long>(st.texUpdateUs),
        static_cast<unsigned long long>(st.stateBlockDiffApplies),
        static_cast<unsigned long long>(st.stateBlockFullApplies),
        static_cast<unsigned long long>(st.stateBlockCapturesSkipped), static_cast<unsigned long long>(st.resets),
        static_cast<unsigned long long>(at.cacheHits), static_cast<unsigned long long>(animTotal), animPct,
        static_cast<unsigned long long>(at.prefetchDecoded), static_cast<unsigned long long>(at.skippedSelectFrame),
        static_cast<unsigned long long>(at.streamLoadSkipped),
        static_cast<unsigned long long>(at.lockBitsFastCopies),
        static_cast<unsigned long long>(at.poolReuses),
        static_cast<unsigned long long>(at.timeHashUs),
        static_cast<unsigned long long>(at.timeLoadUs),
        static_cast<unsigned long long>(at.timeHitDrawUs),
        static_cast<unsigned long long>(at.timeMissDecodeUs),
        static_cast<unsigned long long>(at.fallbacks), static_cast<unsigned long long>(at.fbReasons),
        static_cast<unsigned long long>(at.evictions),
        static_cast<double>(at.cachedBytes) / (1024.0 * 1024.0), static_cast<unsigned long long>(at.cachedEntries),
        static_cast<unsigned long long>(at.iatHooksInstalled));
    std::fclose(f);
}

// Final rather than virtual destructor so COM vtable layout stays ABI-compatible with IDirect3D9.
class TurboFactory final : public IDirect3D9 {
  public:
    IDirect3D9 *inner = nullptr;
    Config cfg;
    std::atomic<ULONG> refs{1};

    TurboFactory(IDirect3D9 *api, const Config &c) : inner(api), cfg(c) {}
    ~TurboFactory() {
        if (!TurboDevice::isProcessShuttingDown() && inner)
            inner->Release();
    }

#include "IDirect3D9.inc"
};

HRESULT STDMETHODCALLTYPE TurboFactory::QueryInterface(REFIID riid, void **ppvObject) {
    if (!ppvObject)
        return E_POINTER;
    *ppvObject = nullptr;
    if (IsEqualIID(riid, IID_IUnknown) || IsEqualIID(riid, IID_IDirect3D9)) {
        *ppvObject = this;
        AddRef();
        return S_OK;
    }
    return E_NOINTERFACE;
}

ULONG STDMETHODCALLTYPE TurboFactory::AddRef() { return ++refs; }

ULONG STDMETHODCALLTYPE TurboFactory::Release() {
    ULONG n = --refs;
    if (!n)
        delete this;
    return n;
}

HRESULT STDMETHODCALLTYPE TurboFactory::CreateDevice(UINT Adapter, D3DDEVTYPE DeviceType, HWND hFocusWindow,
                                                     DWORD BehaviorFlags,
                                                     D3DPRESENT_PARAMETERS *pPresentationParameters,
                                                     IDirect3DDevice9 **ppReturnedDeviceInterface) {
    if (!ppReturnedDeviceInterface)
        return D3DERR_INVALIDCALL;

    ensureAnimHooks();

    IDirect3DDevice9 *raw = nullptr;
    HRESULT hr =
        inner->CreateDevice(Adapter, DeviceType, hFocusWindow, BehaviorFlags, pPresentationParameters, &raw);
    if (FAILED(hr) || !raw) {
        *ppReturnedDeviceInterface = nullptr;
        return hr;
    }

    auto *wrapped = new (std::nothrow) TurboDevice(raw, this, cfg);
    if (!wrapped) {
        raw->Release();
        *ppReturnedDeviceInterface = nullptr;
        return E_OUTOFMEMORY;
    }
    if (cfg.statsLog) {
        wrapped->onPresentCallback = [](const StateFilterStats &st) { logStatsIfDue(st); };
    }
    *ppReturnedDeviceInterface = wrapped;
    return hr;
}

} // namespace

BOOL WINAPI DllMain(HINSTANCE hinstDLL, DWORD fdwReason, LPVOID lpvReserved) {
    if (fdwReason == DLL_PROCESS_ATTACH) {
        g_selfModule = hinstDLL;
        DisableThreadLibraryCalls(hinstDLL);
    } else if (fdwReason == DLL_PROCESS_DETACH) {
        // Joining worker threads during process termination risks deadlocking under the Windows loader lock.
        if (lpvReserved == nullptr) {
            mmd_turbo::AnimTexAccel::instance().shutdown();
        }
    }
    return TRUE;
}

#define TURBO_EXPORT extern "C" __declspec(dllexport)

TURBO_EXPORT int WINAPI MmdD3D9Plugin_Query(MmdD3D9PluginInfo *info) {
    if (!info || info->structSize < sizeof(MmdD3D9PluginInfo))
        return 0;
    info->abiVersion = MMD_D3D9_PLUGIN_ABI_VERSION;
    info->priority = 100;
    info->flags = 0;
    info->name = "mmd-turbo";
    info->version = "5.1";
    return 1;
}

TURBO_EXPORT void WINAPI MmdD3D9Plugin_SetNext(HMODULE nextD3D9) {
    if (nextD3D9 && nextD3D9 != g_selfModule) {
        g_injectedNextD3D9.store(nextD3D9, std::memory_order_release);
    }
}

TURBO_EXPORT IDirect3D9 *WINAPI Direct3DCreate9(UINT SDKVersion) {
    HMODULE mod = getBackendModule();
    if (!mod)
        return nullptr;
    using FnCreate9 = IDirect3D9 *(WINAPI *)(UINT);
    auto fn = reinterpret_cast<FnCreate9>(reinterpret_cast<void *>(GetProcAddress(mod, "Direct3DCreate9")));
    if (!fn)
        return nullptr;
    IDirect3D9 *raw = fn(SDKVersion);
    if (!raw)
        return nullptr;

    const Config &cfg = getConfig();
    if (!cfg.enable)
        return raw;

    ensureAnimHooks();

    if (!cfg.stateFilter && !cfg.statsLog)
        return raw;

    auto *wrapped = new (std::nothrow) TurboFactory(raw, cfg);
    if (!wrapped) {
        raw->Release();
        return nullptr;
    }
    return wrapped;
}

TURBO_EXPORT HRESULT WINAPI Direct3DCreate9Ex(UINT SDKVersion, IDirect3D9Ex **ppD3D) {
    HMODULE mod = getBackendModule();
    if (!mod)
        return D3DERR_NOTAVAILABLE;
    using FnCreate9Ex = HRESULT(WINAPI *)(UINT, IDirect3D9Ex **);
    auto fn = reinterpret_cast<FnCreate9Ex>(reinterpret_cast<void *>(GetProcAddress(mod, "Direct3DCreate9Ex")));
    return fn ? fn(SDKVersion, ppD3D) : D3DERR_NOTAVAILABLE;
}

#define FORWARD_PERF_RET(retType, name, params, args, fallback)                                                  \
    TURBO_EXPORT retType WINAPI name params {                                                                    \
        using Fn = retType(WINAPI *) params;                                                                     \
        HMODULE mod = getBackendModule();                                                                        \
        static Fn fn = mod ? reinterpret_cast<Fn>(reinterpret_cast<void *>(GetProcAddress(mod, #name))) : nullptr; \
        return fn ? fn args : fallback;                                                                          \
    }

#define FORWARD_PERF_VOID(name, params, args)                                                                    \
    TURBO_EXPORT void WINAPI name params {                                                                       \
        using Fn = void(WINAPI *) params;                                                                        \
        HMODULE mod = getBackendModule();                                                                        \
        static Fn fn = mod ? reinterpret_cast<Fn>(reinterpret_cast<void *>(GetProcAddress(mod, #name))) : nullptr; \
        if (fn)                                                                                                  \
            fn args;                                                                                             \
    }

FORWARD_PERF_RET(int, D3DPERF_BeginEvent, (D3DCOLOR col, LPCWSTR wszName), (col, wszName), -1)
FORWARD_PERF_RET(int, D3DPERF_EndEvent, (), (), -1)
FORWARD_PERF_VOID(D3DPERF_SetMarker, (D3DCOLOR col, LPCWSTR wszName), (col, wszName))
FORWARD_PERF_VOID(D3DPERF_SetRegion, (D3DCOLOR col, LPCWSTR wszName), (col, wszName))
FORWARD_PERF_RET(BOOL, D3DPERF_QueryRepeatFrame, (), (), FALSE)
FORWARD_PERF_VOID(D3DPERF_SetOptions, (DWORD dwOptions), (dwOptions))
FORWARD_PERF_RET(DWORD, D3DPERF_GetStatus, (), (), 0)
FORWARD_PERF_RET(void *, Direct3DShaderValidatorCreate9, (), (), nullptr)
FORWARD_PERF_VOID(DebugSetMute, (), ())
FORWARD_PERF_RET(int, DebugSetLevel, (), (), 0)
FORWARD_PERF_RET(int, Direct3D9EnableMaximizedWindowedModeShim, (UINT enable), (enable), 0)
FORWARD_PERF_VOID(PSGPError, (void *vertex, UINT id, UINT code), (vertex, id, code))
FORWARD_PERF_VOID(PSGPSampleTexture, (void *vertex, UINT a, float (*b)[4], UINT c, float (*d)[4]),
                  (vertex, a, b, c, d))
