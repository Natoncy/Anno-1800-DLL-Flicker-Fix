// AnnoDescriptorFix: a d3d12.dll proxy that enlarges Anno 1800's DirectX 12 descriptor pools in memory.
//
// Anno 1800 (build 2024-11-11, v18.4) creates fixed-size descriptor pools when the DX12 renderer starts:
//   - a CPU (non-shader-visible) CBV/SRV/UAV pool of 65,536 per render context,
//   - a 999,968-entry shader-visible heap: 499,968 permanent descriptors followed by 500,000 per-frame
//     (transient) descriptors split into six slices whose offsets are computed from the permanent size.
// When a pool is full the game only logs "Increase the size of the ... descriptor pool" and keeps going:
// the CPU pool wraps around and overwrites live descriptors, the permanent pool runs into the per-frame
// region. Both corrupt what objects are drawn with, which shows up as flicker and can end in a GPU crash.
//
// The shadow pass culls shadow casters on the GPU. The buffers for that are sized once at startup: the model
// culler for only 26,624 objects and 6,144 draw batches (the renderer is always created in its "small" mode),
// the prop culler from a settings formula (a "double" flag exists but is never set). Every frame the CPU
// collects all shadow-casting objects; if they don't fit, the whole culling pass is skipped and no model
// shadows are drawn that frame, without any log message. Around the limit this toggles from frame to frame:
// the late-game shadow flicker. This DLL raises those capacities as well.
//
// Terrain meshes (1.4): the terrain keeps the vertex and index buffers of its nodes in an LRU cache with a
// budget of 30 MB times the view distance factor (1.05 - 1.75). When a node needs a mesh and the budget is
// used up, the least recently used node loses its mesh, even if that node is on screen. With more terrain in
// view than fits, visible nodes keep evicting each other: single terrain patches drop out of the shadow and
// depth passes for a frame, which shows as flickering shadows and ground. The budget is raised here. This
// code is shared by DX11 and DX12.
//
// Upload ring (1.4, DX12): mapping a dynamic buffer takes the whole buffer size out of a per-context ring
// ("dynamic resource pool 'Upload'"). When the ring is full the map fails, the game logs "Increase the size
// of the dynamic resource pool 'Upload'!" and whatever needed the buffer is dropped for that frame (for the
// shadow cullers: all culled shadows). The rings are enlarged, and the shadow culling buffers are no longer
// made larger than needed, because each of them is taken from the ring in full every frame.
//
// This DLL is loaded by the game instead of System32\d3d12.dll (it lives next to Anno1800.exe), forwards
// every export to the real DLL, and right after the game creates its D3D12 device (before the renderer
// builds its pools) rewrites the pool-size constants in the game's code in memory. Anno1800.exe on disk is
// never modified. Every patch site is verified byte-for-byte first; on any other game build nothing is changed.

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <d3d12.h>
#include <stdio.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>

#define FIX_VERSION "1.5.0"

// ---------------------------------------------------------------------------------------------------------
// Forwarding table for the real System32\d3d12.dll. stubs.asm jumps through g_real; indices must match.

enum ExportIndex : int {
    kOrdinal99,
    kSetAppCompatStringPointer,
    kCreateDevice,
    kGetDebugInterface,
    kCoreCreateLayeredDevice,
    kCoreGetLayeredDeviceSize,
    kCoreRegisterLayers,
    kCreateRootSignatureDeserializer,
    kCreateVersionedRootSignatureDeserializer,
    kDeviceRemovedExtendedData,
    kEnableExperimentalFeatures,
    kGetInterface,
    kPIXEventsReplaceBlock,
    kPIXGetThreadInfo,
    kPIXNotifyWakeFromFenceSignal,
    kPIXReportCounter,
    kSerializeRootSignature,
    kSerializeVersionedRootSignature,
    kGetBehaviorValue,
    kExportCount
};

extern "C" {
void* g_real[kExportCount] = {};
// Ordinal 108 (D3D12DeviceRemovedExtendedData) is a data export in the real DLL. The game never uses it,
// so a zeroed placeholder is exported in its place.
__declspec(align(16)) unsigned char g_dredPlaceholder[256] = {};
void ResolveReal();
}

static const char* const kExportNames[kExportCount] = {
    MAKEINTRESOURCEA(99),
    "SetAppCompatStringPointer",
    "D3D12CreateDevice",
    "D3D12GetDebugInterface",
    "D3D12CoreCreateLayeredDevice",
    "D3D12CoreGetLayeredDeviceSize",
    "D3D12CoreRegisterLayers",
    "D3D12CreateRootSignatureDeserializer",
    "D3D12CreateVersionedRootSignatureDeserializer",
    "D3D12DeviceRemovedExtendedData",
    "D3D12EnableExperimentalFeatures",
    "D3D12GetInterface",
    "D3D12PIXEventsReplaceBlock",
    "D3D12PIXGetThreadInfo",
    "D3D12PIXNotifyWakeFromFenceSignal",
    "D3D12PIXReportCounter",
    "D3D12SerializeRootSignature",
    "D3D12SerializeVersionedRootSignature",
    "GetBehaviorValue",
};

// ---------------------------------------------------------------------------------------------------------
// Settings (AnnoDescriptorFix.ini next to the DLL)

struct Config {
    bool enabled = true;
    UINT cpuPoolSize = 524288;          // game default 65536
    UINT permanentExtra = 500000;       // added to heap and permanent pool if the GPU accepts the larger heap
    UINT minPermanentExtra = 100000;    // below this, use the rebalance fallback instead
    UINT transientToPermanent = 100000; // fallback: taken from transient slice 0 (300000)
    UINT modelCullObjects = 65536;      // game: 26624 shadow-casting model instances per frame
    UINT modelCullBatches = 16384;      // game: 6144 draw batches
    UINT propCullMultiplier = 2;        // 1 = game default, 2 = built-in doubling, 3/5/9 = larger
    float terrainCacheScale = 2.0f;     // baked terrain texture cache (ground textures), 1 = game default
    UINT terrainMeshCacheMB = 512;      // terrain mesh cache budget before the view distance factor; game: 30, 0 = leave
    UINT terrainPageCacheMB = 1024;     // streamed terrain texture pages of all loaded islands; game: 90, 0 = leave
    UINT terrainNodeCacheMB = 1600;     // per-node terrain textures of all loaded islands; game: 80, 0 = leave
    UINT textureBudgetMB = 8192;        // texture streaming budget; game: 768 to about 3300 by card and setting, 0 = leave
    float uploadPoolScale = 2.0f;       // DX12 per-context upload rings, 1 = game default
    bool diagnostics = true;            // log shadow culling load and terrain cache use
    bool shadowCascadeCulling = true;   // game default true: GPU test that sorts shadow casters into cascades
    bool log = true;
};

static Config g_cfg;
static HMODULE g_self;
static wchar_t g_dir[MAX_PATH];

// ---------------------------------------------------------------------------------------------------------
// Logging

static CRITICAL_SECTION g_logLock;
static HANDLE g_logFile = INVALID_HANDLE_VALUE;

static void Log(const char* fmt, ...)
{
    if (g_logFile == INVALID_HANDLE_VALUE)
        return;
    char line[1024];
    SYSTEMTIME t;
    GetLocalTime(&t);
    int n = _snprintf_s(line, sizeof(line), _TRUNCATE, "[%02u:%02u:%02u.%03u] ", t.wHour, t.wMinute, t.wSecond, t.wMilliseconds);
    va_list args;
    va_start(args, fmt);
    int m = _vsnprintf_s(line + n, sizeof(line) - n - 2, _TRUNCATE, fmt, args);
    va_end(args);
    n = (m < 0) ? (int)strlen(line) : n + m;
    line[n++] = '\r';
    line[n++] = '\n';
    EnterCriticalSection(&g_logLock);
    DWORD written;
    WriteFile(g_logFile, line, (DWORD)n, &written, nullptr);
    LeaveCriticalSection(&g_logLock);
}

static void LoadConfigAndOpenLog()
{
    GetModuleFileNameW(g_self, g_dir, MAX_PATH);
    wchar_t* slash = wcsrchr(g_dir, L'\\');
    if (slash)
        slash[1] = 0;

    wchar_t ini[MAX_PATH];
    swprintf_s(ini, L"%sAnnoDescriptorFix.ini", g_dir);
    const wchar_t* s = L"AnnoDescriptorFix";
    g_cfg.enabled = GetPrivateProfileIntW(s, L"Enabled", 1, ini) != 0;
    g_cfg.cpuPoolSize = GetPrivateProfileIntW(s, L"CpuPoolSize", g_cfg.cpuPoolSize, ini);
    g_cfg.permanentExtra = GetPrivateProfileIntW(s, L"PermanentPoolExtra", g_cfg.permanentExtra, ini);
    g_cfg.minPermanentExtra = GetPrivateProfileIntW(s, L"MinPermanentPoolExtra", g_cfg.minPermanentExtra, ini);
    g_cfg.transientToPermanent = GetPrivateProfileIntW(s, L"TransientToPermanent", g_cfg.transientToPermanent, ini);
    g_cfg.modelCullObjects = GetPrivateProfileIntW(s, L"ModelShadowCullObjects", g_cfg.modelCullObjects, ini);
    g_cfg.modelCullBatches = GetPrivateProfileIntW(s, L"ModelShadowCullBatches", g_cfg.modelCullBatches, ini);
    // PropShadowCullDouble=0 (v1.1 setting) still disables the prop change.
    g_cfg.propCullMultiplier = GetPrivateProfileIntW(s, L"PropShadowCullMultiplier", g_cfg.propCullMultiplier, ini);
    if (GetPrivateProfileIntW(s, L"PropShadowCullDouble", 1, ini) == 0)
        g_cfg.propCullMultiplier = 1;
    if (g_cfg.propCullMultiplier != 1 && g_cfg.propCullMultiplier != 2 && g_cfg.propCullMultiplier != 3 &&
        g_cfg.propCullMultiplier != 5 && g_cfg.propCullMultiplier != 9)
        g_cfg.propCullMultiplier = 2;
    wchar_t scale[32] = {};
    GetPrivateProfileStringW(s, L"TerrainCacheScale", L"2.0", scale, 32, ini);
    g_cfg.terrainCacheScale = (float)_wtof(scale);
    if (!(g_cfg.terrainCacheScale >= 1.0f))
        g_cfg.terrainCacheScale = 1.0f;
    if (g_cfg.terrainCacheScale > 8.0f)
        g_cfg.terrainCacheScale = 8.0f;
    // The game compares the budget as a signed 32-bit byte count after multiplying it by the view distance
    // factor (up to 1.75), so 1024 MB is the most that stays below 2 GB.
    g_cfg.terrainMeshCacheMB = GetPrivateProfileIntW(s, L"TerrainMeshCacheMB", g_cfg.terrainMeshCacheMB, ini);
    // Values below the game's own budget are allowed on purpose: a few MB make the cache overflow in any
    // scene, which is the way to see what an overflowing mesh cache looks like (test only).
    if (g_cfg.terrainMeshCacheMB > 1024)
        g_cfg.terrainMeshCacheMB = 1024;
    // Unsigned 32-bit byte count in the game; 3072 MB keeps "used + one page" from wrapping.
    g_cfg.terrainPageCacheMB = GetPrivateProfileIntW(s, L"TerrainPageCacheMB", g_cfg.terrainPageCacheMB, ini);
    if (g_cfg.terrainPageCacheMB && g_cfg.terrainPageCacheMB < 90)
        g_cfg.terrainPageCacheMB = 90;
    if (g_cfg.terrainPageCacheMB > 3072)
        g_cfg.terrainPageCacheMB = 3072;
    // The game compares this one as a signed 32-bit byte count.
    g_cfg.terrainNodeCacheMB = GetPrivateProfileIntW(s, L"TerrainNodeCacheMB", g_cfg.terrainNodeCacheMB, ini);
    if (g_cfg.terrainNodeCacheMB > 2047)
        g_cfg.terrainNodeCacheMB = 2047;
    // 64-bit fields in the game; 64 GB is only a sanity cap.
    g_cfg.textureBudgetMB = GetPrivateProfileIntW(s, L"TextureBudgetMB", g_cfg.textureBudgetMB, ini);
    if (g_cfg.textureBudgetMB > 65536)
        g_cfg.textureBudgetMB = 65536;
    GetPrivateProfileStringW(s, L"UploadPoolScale", L"2.0", scale, 32, ini);
    g_cfg.uploadPoolScale = (float)_wtof(scale);
    if (!(g_cfg.uploadPoolScale >= 1.0f))
        g_cfg.uploadPoolScale = 1.0f;
    if (g_cfg.uploadPoolScale > 4.0f)
        g_cfg.uploadPoolScale = 4.0f;
    g_cfg.diagnostics = GetPrivateProfileIntW(s, L"Diagnostics", 1, ini) != 0;
    g_cfg.shadowCascadeCulling = GetPrivateProfileIntW(s, L"ShadowCascadeCulling", 1, ini) != 0;
    g_cfg.log = GetPrivateProfileIntW(s, L"Log", 1, ini) != 0;

    // Clamp to sane ranges.
    if (g_cfg.cpuPoolSize > 4u * 1024 * 1024)
        g_cfg.cpuPoolSize = 4u * 1024 * 1024;
    if (g_cfg.permanentExtra > 2000000)
        g_cfg.permanentExtra = 2000000;
    if (g_cfg.minPermanentExtra == 0)
        g_cfg.minPermanentExtra = 1;
    if (g_cfg.transientToPermanent > 200000)
        g_cfg.transientToPermanent = 200000;
    if (g_cfg.modelCullObjects > 1048576)
        g_cfg.modelCullObjects = 1048576;
    if (g_cfg.modelCullBatches > 262144)
        g_cfg.modelCullBatches = 262144;

    if (!g_cfg.log)
        return;
    // Append across game starts (a quick restart must not wipe the previous session); start over above 4 MB.
    wchar_t logPath[MAX_PATH];
    swprintf_s(logPath, L"%sAnnoDescriptorFix.log", g_dir);
    g_logFile = CreateFileW(logPath, FILE_APPEND_DATA, FILE_SHARE_READ, nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    LARGE_INTEGER logSize = {};
    if (g_logFile != INVALID_HANDLE_VALUE && GetFileSizeEx(g_logFile, &logSize) && logSize.QuadPart > 4 * 1024 * 1024) {
        CloseHandle(g_logFile);
        g_logFile = CreateFileW(logPath, GENERIC_WRITE, FILE_SHARE_READ, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    }
    if (g_logFile != INVALID_HANDLE_VALUE) {
        SYSTEMTIME t;
        GetLocalTime(&t);
        char header[96];
        int n = _snprintf_s(header, sizeof(header), _TRUNCATE, "\r\n===== %04u-%02u-%02u =====\r\n", t.wYear, t.wMonth, t.wDay);
        DWORD written;
        WriteFile(g_logFile, header, (DWORD)n, &written, nullptr);
    }
}

// ---------------------------------------------------------------------------------------------------------
// Real d3d12.dll

static INIT_ONCE g_resolveOnce = INIT_ONCE_STATIC_INIT;
static HMODULE g_realModule;

static BOOL CALLBACK ResolveOnce(PINIT_ONCE, PVOID, PVOID*)
{
    wchar_t path[MAX_PATH];
    UINT n = GetSystemDirectoryW(path, MAX_PATH);
    if (n == 0 || n > MAX_PATH - 16) {
        Log("ERROR: GetSystemDirectoryW failed (%lu)", GetLastError());
        return TRUE;
    }
    wcscat_s(path, L"\\d3d12.dll");
    g_realModule = LoadLibraryW(path);
    if (!g_realModule || g_realModule == g_self) {
        Log("ERROR: could not load the real %ls (error %lu)", path, GetLastError());
        g_realModule = nullptr;
        return TRUE;
    }
    int found = 0;
    for (int i = 0; i < kExportCount; ++i) {
        g_real[i] = reinterpret_cast<void*>(GetProcAddress(g_realModule, kExportNames[i]));
        if (g_real[i])
            ++found;
    }
    Log("Real d3d12.dll: %ls, %d/%d exports resolved", path, found, (int)kExportCount);
    return TRUE;
}

extern "C" void ResolveReal()
{
    InitOnceExecuteOnce(&g_resolveOnce, ResolveOnce, nullptr, nullptr);
}

// ---------------------------------------------------------------------------------------------------------
// Patch sites in Anno1800.exe (build 2024-11-11 14:14:36, v18.4.1412158). RVAs are relative to the image base
// (the exe uses ASLR). Each signature covers the whole instruction plus the next bytes.

struct PatchSite {
    const char* name;
    DWORD rva;
    BYTE sig[12];
    int sigLen;
    int immOffset; // offset of the 32-bit immediate inside the signature
    UINT original;
};

static const PatchSite kCpuPool = {"CPU CBV/SRV/UAV pool size", 0x1D6A014, {0xC7, 0x45, 0xEC, 0x00, 0x00, 0x01, 0x00, 0xB9, 0x48, 0x00, 0x00, 0x00}, 12, 3, 65536};
static const PatchSite kHeapSize = {"shader-visible heap size", 0x1D543EE, {0xC7, 0x44, 0x24, 0x2C, 0x20, 0x42, 0x0F, 0x00, 0x8D, 0x4D, 0x30, 0xE8}, 12, 4, 999968};
static const PatchSite kPermSize = {"permanent GPU pool size", 0x1D5449A, {0xC7, 0x44, 0x24, 0x2C, 0x00, 0xA1, 0x07, 0x00, 0xB9, 0x80, 0x00, 0x00}, 12, 4, 499968};
static const PatchSite kT0Size = {"transient slice 0 size", 0x1D6A1AC, {0xBA, 0xE0, 0x93, 0x04, 0x00, 0xEB, 0x30}, 7, 1, 300000};
static const PatchSite kT1Off = {"transient slice 1 offset", 0x1D6A1B3, {0x41, 0xB8, 0xE0, 0x93, 0x04, 0x00, 0xEB, 0x23}, 8, 2, 300000};
static const PatchSite kT2Off = {"transient slice 2 offset", 0x1D6A1BB, {0x41, 0xB8, 0x10, 0x09, 0x05, 0x00, 0xEB, 0x1B}, 8, 2, 330000};
static const PatchSite kT3Off = {"transient slice 3 offset", 0x1D6A1C8, {0x41, 0xB8, 0x40, 0x7E, 0x05, 0x00, 0xEB, 0x13}, 8, 2, 360000};
static const PatchSite kT4Off = {"transient slice 4 offset", 0x1D6A1D0, {0x41, 0xB8, 0xC0, 0xB6, 0x06, 0x00, 0xEB, 0x06}, 8, 2, 440000};
static const PatchSite kT5Off = {"transient slice 5 offset", 0x1D6A1D8, {0x41, 0xB8, 0xF0, 0x2B, 0x07, 0x00, 0xBA, 0x30}, 8, 2, 470000};
static const PatchSite* const kTransientOffsets[] = {&kT1Off, &kT2Off, &kT3Off, &kT4Off, &kT5Off};

// Shadow GPU culling capacities (CModelRenderer::Create -> 0x141D94D10, called with "small" = true).
static const PatchSite kModelCullBatches = {"model shadow cull draw batches", 0x1D94DD5, {0xB8, 0x00, 0x18, 0x00, 0x00, 0x41, 0xBE, 0x00, 0x60, 0x00, 0x00, 0x84}, 12, 1, 6144};
static const PatchSite kModelCullObjects = {"model shadow cull objects", 0x1D94DE6, {0xB8, 0x00, 0x68, 0x00, 0x00, 0x41, 0xBF, 0x00, 0xA0, 0x01, 0x00, 0x44}, 12, 1, 26624};
// The two calls of the prop culler buffer setup (0x141DA0F10) pass "double capacity" = false via
// "xor edx, edx"; replaced by "mov dl, 1" (same length).
static const PatchSite kPropCullCall1 = {"prop shadow cull capacity (call 1)", 0x1DA072F, {0x33, 0xD2, 0x48, 0x8B, 0xCE, 0xE8, 0xD7, 0x07, 0x00, 0x00}, 10, 0, 0};
static const PatchSite kPropCullCall2 = {"prop shadow cull capacity (call 2)", 0x1DA0C97, {0x33, 0xD2, 0xE8, 0x72, 0x02, 0x00, 0x00}, 7, 0, 0};
// The doubling itself: "lea r14d, [rax+rax]" (batches) and "lea r15d, [rcx+rcx]" (objects). Changing the SIB
// scale turns x2 into x3, x5 or x9 without changing the instruction length. immOffset = offset of the SIB byte.
static const PatchSite kPropBatchLea = {"prop shadow cull batches", 0x1DA108D, {0x44, 0x8D, 0x34, 0x00, 0x40, 0x84, 0xFF, 0x44, 0x0F, 0x44, 0xF0, 0x44}, 12, 3, 0};
static const PatchSite kPropObjectLea = {"prop shadow cull objects", 0x1DA1098, {0x44, 0x8D, 0x3C, 0x09, 0x44, 0x0F, 0x44, 0xF9, 0xC7, 0x45, 0xA7, 0x01}, 12, 3, 0};

// Terrain mesh cache (0x141EB98C0, "make room for N bytes"): limit = settings[+0x168] * settings[+0xB0].
// "mov eax, [r8+168h]" (7 bytes) becomes "mov eax, imm32; 66 nop" so the budget no longer comes from the
// game's 30 MB setting. The multiplication by the view distance factor stays.
static const PatchSite kMeshCacheBudget = {"terrain mesh cache budget", 0x1EB98D9, {0x41, 0x8B, 0x80, 0x68, 0x01, 0x00, 0x00, 0xF3, 0x48, 0x0F, 0x2A, 0xC0}, 12, 0, 31457280};

// Streamed terrain pages (tint, normal and other page textures the terrain is baked from). The terrain cache
// init stores a fixed budget, "mov dword ptr [rdi+4], 5A00000h" (90 MB), into the page cache it creates at
// [terrain cache + 0xD8]. That one budget covers every island of every loaded session. Each streamed
// texture's coarsest page is never evicted (trim at 0x141DD3130), so with many islands loaded those alone can
// use it up; every other page is then dropped the frame after its last use and has to be read from disk
// again, at most one request per texture every two frames (0x141DCFCD0). Until a node's page is back, the
// node is baked from the coarsest page: blurry terrain.
// Terrain node textures: a second cache of the terrain singleton, [0x62BC758]+0xC0 (+0x20 enabled, +0x24 bytes
// used). Its trim (0x14F9937F0, in the .text1 section, reached through a jmp at 0x141DDCA80) removes entries
// while more than "cmp dword ptr [rdi+24h], 5000000h" (80 MB) is used, for all islands of all loaded sessions.
// Both compares of that limit are patched (signed 32-bit, so at most 2047 MB). Same sites as the
// flicker-fix-main launcher, which sets 1600 MB.
static const PatchSite kNodeCacheLimit1 = {"terrain node texture limit (1)", 0xF993842, {0x81, 0x7F, 0x24, 0x00, 0x00, 0x00, 0x05, 0x0F, 0x8E, 0x00, 0x01, 0x00}, 12, 3, 0x5000000};
static const PatchSite kNodeCacheLimit2 = {"terrain node texture limit (2)", 0xF993926, {0x81, 0x7F, 0x24, 0x00, 0x00, 0x00, 0x05, 0x0F, 0x8F, 0x5D, 0xFF, 0xFF}, 12, 3, 0x5000000};

static const PatchSite kPageCacheBudget = {"terrain page cache budget (bytes)", 0x1EB7AEB, {0xC7, 0x47, 0x04, 0x00, 0x00, 0xA0, 0x05, 0xB8, 0x00, 0x80, 0x00, 0x00}, 12, 3, 0x5A00000};

// Per-context upload rings (rd3d::CDynamicResourcePool12 'Upload'), sizes chosen by render context index in
// the context setup at 0x141D69DF0: 0 -> 400 MB, 1 -> 300 MB, 2 and 5 -> 160 MB, 3 -> 40 MB, others 100 MB.
static const PatchSite kUploadOther = {"upload ring (other contexts)", 0x1D69ECA, {0x48, 0xC7, 0x45, 0xE4, 0x00, 0x00, 0x40, 0x06, 0xC7, 0x45, 0xEC, 0xC3}, 12, 4, 0x6400000};
static const PatchSite kUpload25 = {"upload ring (contexts 2 and 5)", 0x1D69EFA, {0xC7, 0x45, 0xE4, 0x00, 0x00, 0x00, 0x0A, 0xEB, 0x19}, 9, 3, 0xA000000};
static const PatchSite kUpload3 = {"upload ring (context 3)", 0x1D69F03, {0xC7, 0x45, 0xE4, 0x00, 0x00, 0x80, 0x02, 0xEB, 0x10}, 9, 3, 0x2800000};
static const PatchSite kUpload1 = {"upload ring (context 1)", 0x1D69F0C, {0xC7, 0x45, 0xE4, 0x00, 0x00, 0xC0, 0x12, 0xEB, 0x07}, 9, 3, 0x12C00000};
static const PatchSite kUpload0 = {"upload ring (context 0)", 0x1D69F15, {0xC7, 0x45, 0xE4, 0x00, 0x00, 0x00, 0x19, 0x49, 0x8B, 0xDF, 0x83, 0xFF}, 12, 3, 0x19000000};
static const PatchSite* const kUploadSites[] = {&kUpload0, &kUpload1, &kUpload25, &kUpload3, &kUploadOther};

// Hook sites (function starts). The first 'stolen' bytes are whole, position-independent instructions.
struct HookSite {
    const char* name;
    DWORD rva;
    BYTE sig[20];
    int sigLen;
    int stolen;
};
static const HookSite kModelDispatchHook = {"model shadow cull dispatch", 0x1ED6E90, {0x40, 0x53, 0x55, 0x57, 0x48, 0x83, 0xEC, 0x60, 0x65, 0x48, 0x8B, 0x04, 0x25, 0x58, 0x00, 0x00, 0x00, 0x48, 0x8B, 0xD9}, 20, 17};
static const HookSite kPropDispatchHook = {"prop shadow cull dispatch", 0x1F087A0, {0x40, 0x53, 0x55, 0x57, 0x48, 0x83, 0xEC, 0x60, 0x65, 0x48, 0x8B, 0x04, 0x25, 0x58, 0x00, 0x00, 0x00, 0x48, 0x8B, 0xD9}, 20, 17};
// Texture streaming budget (texture manager [0x62BC750] + 0x50: +0xE0 bytes resident, +0xF0 low and +0xF8 high
// watermark). 0x141DEC590 sets high = max(uint32(0.3 x adapter memory), (3 - texture setting) x 512 MB + 256 MB),
// low = 2/3 high. The cast to 32 bits wraps on cards with more than about 13.6 GB (16 GB -> 1792 MB, 24 GB ->
// 3276 MB). Above low the streamer drops the top mip of textures not used lately (0x141DEC6F0), and it only
// loads more detail while resident + pending stays below high.
static const HookSite kTextureBudgetHook = {"texture streaming budget", 0x1DEC590, {0x48, 0x89, 0x5C, 0x24, 0x10, 0x48, 0x89, 0x7C, 0x24, 0x18, 0x55, 0x48, 0x8B, 0xEC, 0x48, 0x83, 0xEC, 0x70, 0x48, 0x8B}, 20, 14};
static const HookSite kTerrainCacheHook = {"terrain texture cache setup", 0x1EBA720, {0x48, 0x89, 0x4C, 0x24, 0x08, 0x55, 0x53, 0x56, 0x57, 0x41, 0x54, 0x41, 0x55, 0x41, 0x56, 0x41, 0x57, 0x48, 0x8D, 0x6C}, 20, 15};

// Globals in the game image (RVAs).
static const DWORD kSettingsGlobal = 0x62BC5E8;      // render settings; +0x164 terrain cache budget, +0xB0 cache factor
static const DWORD kModelRendererGlobal = 0x62BC6B0; // +0x8C0 cull input buffer, +0x8C8 input draw args buffer
static const DWORD kPropRendererGlobal = 0x62BC688;  // +0xC0 cull input buffer, +0xC8 input draw args buffer
// Terrain cache: +0x48 bytes held in mesh buffers, +0x70 vector<int> of free baked texture slices,
// +0xD8 streamed page cache (+4 budget in bytes, +8 bytes used, +0x50 page count). The request counters at
// +0x238..+0x244 are reset every frame by the game, so they are no use for a 10 s summary.
static const DWORD kTerrainCacheGlobal = 0x62BC758;
static const DWORD kTextureManagerGlobal = 0x62BC750; // vtable 0x1451F3300 (DX12) or 0x1451F4CA8 (DX11)
static const DWORD kTextureManagerVtblDx12 = 0x51F3300;
static const DWORD kTextureManagerVtblDx11 = 0x51F4CA8;

static UINT g_meshBudgetBytes; // budget written into the game's code, 0 = not patched
static UINT g_pageBudgetBytes; // page cache budget to apply, 0 = leave the game's 90 MB
static UINT g_nodeLimitBytes;  // node texture limit written into the game's code, 0 = not patched
static UINT64 g_textureBudgetBytes; // texture streaming high watermark to enforce, 0 = leave
static UINT g_terrainSlices;   // baked texture slices the cache was created with

static DWORD ImageSize(const BYTE* base)
{
    MEMORY_BASIC_INFORMATION mbi;
    if (!base || !VirtualQuery(base, &mbi, sizeof(mbi)) || mbi.State != MEM_COMMIT)
        return 0;
    auto dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
    if (dos->e_magic != IMAGE_DOS_SIGNATURE || dos->e_lfanew <= 0 || dos->e_lfanew > 0x1000)
        return 0;
    auto nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(base + dos->e_lfanew);
    if (nt->Signature != IMAGE_NT_SIGNATURE || nt->OptionalHeader.Magic != IMAGE_NT_OPTIONAL_HDR64_MAGIC)
        return 0;
    return nt->OptionalHeader.SizeOfImage;
}

static bool SiteMatches(const BYTE* base, DWORD imageSize, const PatchSite& s)
{
    if (s.rva + (DWORD)s.sigLen > imageSize)
        return false;
    return memcmp(base + s.rva, s.sig, (size_t)s.sigLen) == 0;
}

static UINT ReadImm(const BYTE* base, const PatchSite& s)
{
    UINT v;
    memcpy(&v, base + s.rva + s.immOffset, sizeof(v));
    return v;
}

static bool WriteImm(BYTE* base, const PatchSite& s, UINT value)
{
    BYTE* p = base + s.rva + s.immOffset;
    DWORD old;
    if (!VirtualProtect(p, sizeof(value), PAGE_EXECUTE_READWRITE, &old) &&
        !VirtualProtect(p, sizeof(value), PAGE_READWRITE, &old) &&
        !VirtualProtect(p, sizeof(value), PAGE_WRITECOPY, &old)) {
        Log("  ERROR: VirtualProtect failed for %s (%lu)", s.name, GetLastError());
        return false;
    }
    memcpy(p, &value, sizeof(value));
    DWORD tmp;
    VirtualProtect(p, sizeof(value), old, &tmp);
    FlushInstructionCache(GetCurrentProcess(), p, sizeof(value));
    bool ok = ReadImm(base, s) == value;
    Log("  %s: %u -> %u%s", s.name, s.original, value, ok ? "" : "  (VERIFY FAILED)");
    return ok;
}

// Replaces "xor edx, edx" (33 D2) at the start of the site with "mov dl, 1" (B2 01).
static bool WriteFlagTrue(BYTE* base, const PatchSite& s)
{
    static const BYTE kMovDl1[2] = {0xB2, 0x01};
    BYTE* p = base + s.rva;
    DWORD old;
    if (!VirtualProtect(p, sizeof(kMovDl1), PAGE_EXECUTE_READWRITE, &old) &&
        !VirtualProtect(p, sizeof(kMovDl1), PAGE_READWRITE, &old) &&
        !VirtualProtect(p, sizeof(kMovDl1), PAGE_WRITECOPY, &old)) {
        Log("  ERROR: VirtualProtect failed for %s (%lu)", s.name, GetLastError());
        return false;
    }
    memcpy(p, kMovDl1, sizeof(kMovDl1));
    DWORD tmp;
    VirtualProtect(p, sizeof(kMovDl1), old, &tmp);
    FlushInstructionCache(GetCurrentProcess(), p, sizeof(kMovDl1));
    bool ok = memcmp(p, kMovDl1, sizeof(kMovDl1)) == 0;
    Log("  %s: single -> doubled%s", s.name, ok ? "" : "  (VERIFY FAILED)");
    return ok;
}

// Rewrites the SIB byte of "lea r, [x+x]" so it becomes "lea r, [x+x*k]" (multiplier 1+k).
static bool WriteSib(BYTE* base, const PatchSite& s, BYTE sib, UINT multiplier)
{
    BYTE* p = base + s.rva + s.immOffset;
    DWORD old;
    if (!VirtualProtect(p, 1, PAGE_EXECUTE_READWRITE, &old) && !VirtualProtect(p, 1, PAGE_READWRITE, &old) &&
        !VirtualProtect(p, 1, PAGE_WRITECOPY, &old)) {
        Log("  ERROR: VirtualProtect failed for %s (%lu)", s.name, GetLastError());
        return false;
    }
    *p = sib;
    DWORD tmp;
    VirtualProtect(p, 1, old, &tmp);
    FlushInstructionCache(GetCurrentProcess(), p, 1);
    bool ok = *p == sib;
    Log("  %s: x2 -> x%u%s", s.name, multiplier, ok ? "" : "  (VERIFY FAILED)");
    return ok;
}

// Replaces "mov eax, [r8+168h]" with "mov eax, <bytes>" followed by a two-byte nop.
static bool WriteMeshBudget(BYTE* base, const PatchSite& s, UINT bytes)
{
    BYTE code[7] = {0xB8, 0, 0, 0, 0, 0x66, 0x90};
    memcpy(code + 1, &bytes, sizeof(bytes));
    BYTE* p = base + s.rva;
    DWORD old;
    if (!VirtualProtect(p, sizeof(code), PAGE_EXECUTE_READWRITE, &old) &&
        !VirtualProtect(p, sizeof(code), PAGE_READWRITE, &old) &&
        !VirtualProtect(p, sizeof(code), PAGE_WRITECOPY, &old)) {
        Log("  ERROR: VirtualProtect failed for %s (%lu)", s.name, GetLastError());
        return false;
    }
    memcpy(p, code, sizeof(code));
    DWORD tmp;
    VirtualProtect(p, sizeof(code), old, &tmp);
    FlushInstructionCache(GetCurrentProcess(), p, sizeof(code));
    bool ok = memcmp(p, code, sizeof(code)) == 0;
    Log("  %s: %u MB -> %u MB, times the view distance factor%s", s.name, s.original >> 20, bytes >> 20, ok ? "" : "  (VERIFY FAILED)");
    return ok;
}

// Largest extra (<= want, halving down to minExtra) for which the GPU accepts a shader-visible
// CBV/SRV/UAV heap of 999,968 + extra descriptors. 0 if none.
static UINT ProbeHeapExtra(ID3D12Device* dev, UINT want, UINT minExtra)
{
    if (!dev || !want)
        return 0;
    D3D12_FEATURE_DATA_D3D12_OPTIONS opt = {};
    if (SUCCEEDED(dev->CheckFeatureSupport(D3D12_FEATURE_D3D12_OPTIONS, &opt, sizeof(opt))))
        Log("  GPU resource binding tier: %d", (int)opt.ResourceBindingTier);
    for (UINT extra = want; extra >= minExtra && extra > 0; extra /= 2) {
        D3D12_DESCRIPTOR_HEAP_DESC d = {};
        d.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
        d.NumDescriptors = kHeapSize.original + extra;
        d.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
        ID3D12DescriptorHeap* heap = nullptr;
        HRESULT hr = dev->CreateDescriptorHeap(&d, IID_PPV_ARGS(&heap));
        Log("  probe shader-visible heap of %u descriptors: %s (0x%08lX)", d.NumDescriptors, SUCCEEDED(hr) ? "ok" : "rejected", (unsigned long)hr);
        if (SUCCEEDED(hr)) {
            heap->Release();
            return extra;
        }
    }
    return 0;
}

// Verifies the sites in the image at 'base' and rewrites the pool sizes. Returns the number of patched sites.
static int ApplyPatches(BYTE* base, ID3D12Device* dev)
{
    const DWORD size = ImageSize(base);
    const bool cpuOk = size && SiteMatches(base, size, kCpuPool);
    const bool heapOk = size && SiteMatches(base, size, kHeapSize) && SiteMatches(base, size, kPermSize);
    bool transientOk = size && SiteMatches(base, size, kT0Size);
    for (const PatchSite* s : kTransientOffsets)
        transientOk = transientOk && SiteMatches(base, size, *s);

    const bool modelCullOk = size && SiteMatches(base, size, kModelCullBatches) && SiteMatches(base, size, kModelCullObjects);
    const bool propCullOk = size && SiteMatches(base, size, kPropCullCall1) && SiteMatches(base, size, kPropCullCall2) &&
                            SiteMatches(base, size, kPropBatchLea) && SiteMatches(base, size, kPropObjectLea);

    const bool meshOk = size && SiteMatches(base, size, kMeshCacheBudget);
    const bool pageOk = size && SiteMatches(base, size, kPageCacheBudget);
    const bool nodeOk = size && SiteMatches(base, size, kNodeCacheLimit1) && SiteMatches(base, size, kNodeCacheLimit2);
    bool uploadOk = size != 0;
    for (const PatchSite* s : kUploadSites)
        uploadOk = uploadOk && SiteMatches(base, size, *s);

    Log("Patch sites: CPU pool %s, GPU heap/permanent pool %s, transient slices %s, model shadow culler %s, prop shadow culler %s, "
        "terrain mesh cache %s, terrain page cache %s, terrain node textures %s, upload rings %s",
        cpuOk ? "found" : "NOT FOUND", heapOk ? "found" : "NOT FOUND", transientOk ? "found" : "NOT FOUND",
        modelCullOk ? "found" : "NOT FOUND", propCullOk ? "found" : "NOT FOUND", meshOk ? "found" : "NOT FOUND",
        pageOk ? "found" : "NOT FOUND", nodeOk ? "found" : "NOT FOUND", uploadOk ? "found" : "NOT FOUND");
    if (!cpuOk && !heapOk && !modelCullOk && !propCullOk && !meshOk && !pageOk && !nodeOk && !uploadOk) {
        Log("This is not the supported Anno1800.exe build (2024-11-11, v18.4). Nothing was changed.");
        return 0;
    }

    int patched = 0;
    if (meshOk && g_cfg.terrainMeshCacheMB) {
        Log("Terrain mesh cache:");
        const UINT bytes = g_cfg.terrainMeshCacheMB << 20;
        if (WriteMeshBudget(base, kMeshCacheBudget, bytes)) {
            g_meshBudgetBytes = bytes;
            ++patched;
        }
    }
    if (pageOk && g_cfg.terrainPageCacheMB > (kPageCacheBudget.original >> 20)) {
        Log("Terrain page cache (%u MB -> %u MB):", kPageCacheBudget.original >> 20, g_cfg.terrainPageCacheMB);
        const UINT bytes = g_cfg.terrainPageCacheMB << 20;
        if (WriteImm(base, kPageCacheBudget, bytes)) {
            g_pageBudgetBytes = bytes; // also applied at run time if the cache already exists
            ++patched;
        }
    }
    if (nodeOk && g_cfg.terrainNodeCacheMB) {
        Log("Terrain node textures (%u MB -> %u MB):", kNodeCacheLimit1.original >> 20, g_cfg.terrainNodeCacheMB);
        const UINT bytes = g_cfg.terrainNodeCacheMB << 20;
        const int done = (int)WriteImm(base, kNodeCacheLimit1, bytes) + (int)WriteImm(base, kNodeCacheLimit2, bytes);
        if (done == 2)
            g_nodeLimitBytes = bytes;
        patched += done;
    }
    // Applied by a hook on the function that computes it (installed with the other hooks).
    if (g_cfg.textureBudgetMB)
        g_textureBudgetBytes = (UINT64)g_cfg.textureBudgetMB << 20;
    if (uploadOk && g_cfg.uploadPoolScale > 1.0f) {
        Log("Upload rings (DX12 only):");
        for (const PatchSite* s : kUploadSites) {
            // Ring positions are 32-bit; 1 GB per ring keeps head + used far below 4 GB. Whole megabytes.
            double want = (double)s->original * g_cfg.uploadPoolScale;
            if (want > 1073741824.0)
                want = 1073741824.0;
            const UINT value = (UINT)want & ~0xFFFFFu;
            if (value > s->original)
                patched += WriteImm(base, *s, value);
        }
    }
    if (modelCullOk) {
        Log("Shadow culling capacities:");
        if (g_cfg.modelCullObjects > kModelCullObjects.original)
            patched += WriteImm(base, kModelCullObjects, g_cfg.modelCullObjects);
        if (g_cfg.modelCullBatches > kModelCullBatches.original)
            patched += WriteImm(base, kModelCullBatches, g_cfg.modelCullBatches);
    }
    if (propCullOk && g_cfg.propCullMultiplier > 1) {
        patched += WriteFlagTrue(base, kPropCullCall1);
        patched += WriteFlagTrue(base, kPropCullCall2);
        if (g_cfg.propCullMultiplier > 2) {
            const BYTE scaleBits = g_cfg.propCullMultiplier == 3 ? 0x40 : g_cfg.propCullMultiplier == 5 ? 0x80 : 0xC0;
            patched += WriteSib(base, kPropBatchLea, (BYTE)(0x00 | scaleBits), g_cfg.propCullMultiplier);
            patched += WriteSib(base, kPropObjectLea, (BYTE)(0x09 | scaleBits), g_cfg.propCullMultiplier);
        }
    }

    if (cpuOk && g_cfg.cpuPoolSize > kCpuPool.original)
        patched += WriteImm(base, kCpuPool, g_cfg.cpuPoolSize);

    if (heapOk) {
        UINT extra = (g_cfg.permanentExtra >= g_cfg.minPermanentExtra) ? ProbeHeapExtra(dev, g_cfg.permanentExtra, g_cfg.minPermanentExtra) : 0;
        if (extra) {
            Log("Growing the shader-visible heap by %u (per-frame slices move up automatically):", extra);
            patched += WriteImm(base, kHeapSize, kHeapSize.original + extra);
            patched += WriteImm(base, kPermSize, kPermSize.original + extra);
        } else if (transientOk && g_cfg.transientToPermanent > 0) {
            const UINT r = g_cfg.transientToPermanent;
            Log("GPU does not accept a larger heap; moving %u descriptors from per-frame slice 0 to the permanent pool:", r);
            patched += WriteImm(base, kPermSize, kPermSize.original + r);
            patched += WriteImm(base, kT0Size, kT0Size.original - r);
            for (const PatchSite* s : kTransientOffsets)
                patched += WriteImm(base, *s, s->original - r);
        } else {
            Log("Permanent GPU pool left unchanged.");
        }
    }
    return patched;
}

// ---------------------------------------------------------------------------------------------------------
// Hooks (detours): a 14-byte absolute jump at the function start, the stolen instructions go to a trampoline.

static BYTE* g_gameBase;

template <typename T>
static T ReadAt(const BYTE* p)
{
    T v;
    memcpy(&v, p, sizeof(v));
    return v;
}

static bool Readable(const void* p, size_t len)
{
    MEMORY_BASIC_INFORMATION mbi;
    if (!p || !VirtualQuery(p, &mbi, sizeof(mbi)) || mbi.State != MEM_COMMIT || (mbi.Protect & (PAGE_NOACCESS | PAGE_GUARD)))
        return false;
    return (const BYTE*)p + len <= (const BYTE*)mbi.BaseAddress + mbi.RegionSize;
}

static bool InstallDetour(BYTE* base, DWORD imageSize, const HookSite& h, void* hook, void** original)
{
    if (h.rva + (DWORD)h.sigLen > imageSize || memcmp(base + h.rva, h.sig, (size_t)h.sigLen) != 0) {
        Log("  hook %s: signature not found, skipped", h.name);
        return false;
    }
    BYTE* target = base + h.rva;
    BYTE* tramp = static_cast<BYTE*>(VirtualAlloc(nullptr, 64, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE));
    if (!tramp)
        return false;
    memcpy(tramp, target, (size_t)h.stolen);
    tramp[h.stolen] = 0xFF; // jmp qword [rip+0]
    tramp[h.stolen + 1] = 0x25;
    memset(tramp + h.stolen + 2, 0, 4);
    UINT64 back = reinterpret_cast<UINT64>(target + h.stolen);
    memcpy(tramp + h.stolen + 6, &back, 8);

    BYTE jump[14] = {0xFF, 0x25, 0, 0, 0, 0};
    UINT64 dest = reinterpret_cast<UINT64>(hook);
    memcpy(jump + 6, &dest, 8);
    DWORD old;
    if (!VirtualProtect(target, (size_t)h.stolen, PAGE_EXECUTE_READWRITE, &old) &&
        !VirtualProtect(target, (size_t)h.stolen, PAGE_WRITECOPY, &old)) {
        VirtualFree(tramp, 0, MEM_RELEASE);
        Log("  hook %s: VirtualProtect failed (%lu)", h.name, GetLastError());
        return false;
    }
    *original = tramp;
    memcpy(target, jump, sizeof(jump));
    memset(target + sizeof(jump), 0x90, (size_t)h.stolen - sizeof(jump));
    DWORD tmp;
    VirtualProtect(target, (size_t)h.stolen, old, &tmp);
    FlushInstructionCache(GetCurrentProcess(), target, (size_t)h.stolen);
    Log("  hook %s installed", h.name);
    return true;
}

using Fn4 = UINT64(__fastcall*)(void*, void*, void*, void*);
static Fn4 g_modelDispatchOrig, g_propDispatchOrig, g_terrainCacheOrig, g_textureBudgetOrig;

// Shadow culling load: per 10 s window, peak objects/batches vs. capacity and frames over capacity
// (on those frames the game skips the whole culled shadow pass).
// A pass can also come back "not done" although the lists fit: the dispatch maps its buffers first, and in
// DX12 that fails when the upload ring is full. A render context that never culls (no shadows in that view)
// reports "not done" every time, so only contexts that also had successful passes in the window are counted.
struct CullContext {
    const void* ctx;
    UINT64 done, notDone;
};
struct CullStats {
    const char* name;
    UINT64 calls, overCapacity, totalOver, totalDropped;
    UINT maxObjects, maxBatches, capObjects, capBatches;
    ULONGLONG windowStart;
    CullContext contexts[8];
};
static CullStats g_modelStats = {"Model shadows"};
static CullStats g_propStats = {"Prop shadows"};
static CRITICAL_SECTION g_statsLock;

static UINT VectorCount(const BYTE* vec, UINT stride)
{
    const BYTE* first = ReadAt<const BYTE*>(vec);
    const BYTE* last = ReadAt<const BYTE*>(vec + 8);
    return (first && last > first) ? (UINT)((last - first) / stride) : 0;
}

static UINT BufferCapacity(DWORD globalRva, DWORD fieldOffset)
{
    const BYTE* owner = ReadAt<const BYTE*>(g_gameBase + globalRva);
    if (!Readable(owner + fieldOffset, 8))
        return 0;
    const BYTE* buffer = ReadAt<const BYTE*>(owner + fieldOffset);
    if (!Readable(buffer + 0x30, 8))
        return 0;
    UINT bytes = ReadAt<UINT>(buffer + 0x30), stride = ReadAt<UINT>(buffer + 0x34);
    return stride ? bytes / stride : 0;
}

// Returns true when a 10 s window was closed and logged.
static bool RecordCull(CullStats& s, const void* ctx, bool done, UINT objects, UINT batches, UINT capObjects, UINT capBatches)
{
    EnterCriticalSection(&g_statsLock);
    ++s.calls;
    if (objects > s.maxObjects)
        s.maxObjects = objects;
    if (batches > s.maxBatches)
        s.maxBatches = batches;
    s.capObjects = capObjects;
    s.capBatches = capBatches;
    if ((capObjects && objects > capObjects) || (capBatches && batches > capBatches)) {
        ++s.overCapacity;
        ++s.totalOver;
    } else if (objects && batches) {
        CullContext* slot = nullptr;
        for (CullContext& c : s.contexts) {
            if (c.ctx == ctx || !c.ctx) {
                slot = &c;
                break;
            }
        }
        if (slot) {
            slot->ctx = ctx;
            ++(done ? slot->done : slot->notDone);
        }
    }
    ULONGLONG now = GetTickCount64();
    if (!s.windowStart)
        s.windowStart = now;
    const bool close = now - s.windowStart >= 10000;
    if (close) {
        UINT64 dropped = 0;
        for (CullContext& c : s.contexts) {
            if (c.done)
                dropped += c.notDone;
            c = CullContext{};
        }
        s.totalDropped += dropped;
        if (s.maxObjects)
            Log("%s: peak %u / %u objects (%u%%), %u / %u batches; of %llu passes %llu over capacity, %llu dropped although they fit "
                "(totals %llu / %llu)",
                s.name, s.maxObjects, s.capObjects, s.capObjects ? (UINT)(100ull * s.maxObjects / s.capObjects) : 0,
                s.maxBatches, s.capBatches, s.calls, s.overCapacity, dropped, s.totalOver, s.totalDropped);
        s.calls = s.overCapacity = 0;
        s.maxObjects = s.maxBatches = 0;
        s.windowStart = now;
    }
    LeaveCriticalSection(&g_statsLock);
    return close;
}

// Terrain cache use, once per window: mesh bytes against their limit, free baked slices, and the streamed
// page cache. A cache at or above its limit is the one that is thrashing.
// The texture streaming object of the texture manager, or null if the manager is not there or of an unknown type.
static BYTE* TextureStreamer(const char** mode)
{
    BYTE* manager = ReadAt<BYTE*>(g_gameBase + kTextureManagerGlobal);
    if (!Readable(manager, 0x150))
        return nullptr;
    const BYTE* vtbl = ReadAt<const BYTE*>(manager);
    if (vtbl == g_gameBase + kTextureManagerVtblDx12)
        *mode = "DX12";
    else if (vtbl == g_gameBase + kTextureManagerVtblDx11)
        *mode = "DX11";
    else
        return nullptr;
    return manager + 0x50;
}

// Raises the high watermark to the configured budget (never lowers it) and sets low to 2/3 of it, as the game does.
static void RaiseTextureBudget(BYTE* streamer, const char* when)
{
    if (!g_textureBudgetBytes || !Readable(streamer + 0xF0, 16))
        return;
    const UINT64 high = ReadAt<UINT64>(streamer + 0xF8);
    if (high >= g_textureBudgetBytes)
        return;
    const UINT64 newHigh = g_textureBudgetBytes, newLow = newHigh * 2 / 3;
    memcpy(streamer + 0xF0, &newLow, sizeof(newLow));
    memcpy(streamer + 0xF8, &newHigh, sizeof(newHigh));
    Log("Texture streaming budget (%s): %llu MB -> %llu MB; detail is dropped above %llu MB", when, high >> 20, newHigh >> 20,
        newLow >> 20);
}

static UINT64 __fastcall TextureBudgetHook(void* streamer, void* a2, void* a3, void* a4)
{
    UINT64 r = g_textureBudgetOrig(streamer, a2, a3, a4);
    RaiseTextureBudget(static_cast<BYTE*>(streamer), "game computed");
    return r;
}

static void LogTerrainCache()
{
    const BYTE* cache = ReadAt<const BYTE*>(g_gameBase + kTerrainCacheGlobal);
    BYTE* settings = ReadAt<BYTE*>(g_gameBase + kSettingsGlobal);
    if (!Readable(cache, 0x248) || !Readable(settings + 0xB0, 4) || !Readable(settings + 0x168, 4))
        return;
    const UINT used = ReadAt<UINT>(cache + 0x48);
    const UINT budget = g_meshBudgetBytes ? g_meshBudgetBytes : ReadAt<UINT>(settings + 0x168);
    const double limit = (double)budget * ReadAt<float>(settings + 0xB0);
    const UINT freeSlices = VectorCount(cache + 0x70, 4);

    char pagesText[128] = "not created yet";
    BYTE* pages = ReadAt<BYTE*>(cache + 0xD8);
    if (Readable(pages, 0x58)) {
        UINT pageBudget = ReadAt<UINT>(pages + 4);
        // The cache was created before the code patch (or by a code path that does not use it): set the
        // budget on the live object. Only the game's own value is replaced.
        if (g_pageBudgetBytes && pageBudget == kPageCacheBudget.original) {
            memcpy(pages + 4, &g_pageBudgetBytes, sizeof(g_pageBudgetBytes));
            pageBudget = g_pageBudgetBytes;
            Log("Terrain page cache existed already; budget set to %u MB on the live cache", pageBudget >> 20);
        }
        const UINT pageUsed = ReadAt<UINT>(pages + 8);
        _snprintf_s(pagesText, sizeof(pagesText), _TRUNCATE, "%u / %u MB (%u%%) in %llu pages", pageUsed >> 20, pageBudget >> 20,
                    pageBudget ? (UINT)(100ull * pageUsed / pageBudget) : 0, ReadAt<UINT64>(pages + 0x50));
    }
    char nodesText[96] = "not created yet";
    const BYTE* nodes = ReadAt<const BYTE*>(cache + 0xC0);
    if (Readable(nodes, 0x28)) {
        const int nodeUsed = ReadAt<int>(nodes + 0x24);
        const UINT nodeLimit = g_nodeLimitBytes ? g_nodeLimitBytes : kNodeCacheLimit1.original;
        _snprintf_s(nodesText, sizeof(nodesText), _TRUNCATE, "%d / %u MB (%u%%)%s", nodeUsed >> 20, nodeLimit >> 20,
                    nodeUsed > 0 ? (UINT)(100ull * (UINT)nodeUsed / nodeLimit) : 0, ReadAt<BYTE>(nodes + 0x20) ? "" : " (disabled)");
    }
    Log("Terrain: meshes %u / %u MB (%u%%); baked ground textures %u of %u slices free; streamed pages %s; node textures %s",
        used >> 20, (UINT)(limit / 1048576.0), limit > 0 ? (UINT)(100.0 * used / limit) : 0, freeSlices, g_terrainSlices, pagesText,
        nodesText);

    const char* mode = "";
    BYTE* streamer = TextureStreamer(&mode);
    if (streamer) {
        RaiseTextureBudget(streamer, "live");
        const UINT64 resident = ReadAt<UINT64>(streamer + 0xE0), low = ReadAt<UINT64>(streamer + 0xF0),
                     high = ReadAt<UINT64>(streamer + 0xF8);
        Log("Textures (%s): %llu MB resident; detail dropped above %llu MB, no more loaded above %llu MB (%u%%)", mode,
            resident >> 20, low >> 20, high >> 20, high ? (UINT)(100ull * resident / high) : 0);
    }
}

// cModelCullingEnabled / cPropCullingEnabled come from a byte in each renderer (set to 1 in the constructor,
// switchable from the engine's debug UI). 0 skips the shader's per-cascade test: every collected shadow
// caster goes into every cascade. Tried as the default in 1.3 and it made the flicker worse, so the game's
// own value is left alone unless ShadowCascadeCulling=0 is set.
static void DisableCascadeCulling(DWORD rendererGlobal, DWORD flagOffset)
{
    BYTE* renderer = ReadAt<BYTE*>(g_gameBase + rendererGlobal);
    if (Readable(renderer + flagOffset, 1))
        renderer[flagOffset] = 0;
}

static UINT64 __fastcall ModelDispatchHook(void* ctx, void* a2, void* a3, void* a4)
{
    if (!g_cfg.shadowCascadeCulling)
        DisableCascadeCulling(kModelRendererGlobal, 0x8A8);
    UINT64 r = g_modelDispatchOrig(ctx, a2, a3, a4);
    if (g_cfg.diagnostics) {
        const BYTE* c = static_cast<const BYTE*>(ctx);
        if (RecordCull(g_modelStats, ctx, (r & 0xFF) != 0, VectorCount(c + 0x12F0, 48), VectorCount(c + 0x1308, 16),
                       BufferCapacity(kModelRendererGlobal, 0x8C0), BufferCapacity(kModelRendererGlobal, 0x8C8)))
            LogTerrainCache();
    }
    return r;
}

static UINT64 __fastcall PropDispatchHook(void* ctx, void* a2, void* a3, void* a4)
{
    if (!g_cfg.shadowCascadeCulling)
        DisableCascadeCulling(kPropRendererGlobal, 0xA8);
    UINT64 r = g_propDispatchOrig(ctx, a2, a3, a4);
    if (g_cfg.diagnostics) {
        const BYTE* c = static_cast<const BYTE*>(ctx);
        RecordCull(g_propStats, ctx, (r & 0xFF) != 0, VectorCount(c + 0x80B0, 96), VectorCount(c + 0x80C8, 16),
                   BufferCapacity(kPropRendererGlobal, 0xC0), BufferCapacity(kPropRendererGlobal, 0xC8));
    }
    return r;
}

// Baked terrain texture cache: slices = budget (settings+0x164) * factor (settings+0xB0) / bytes per slice.
// The factor is scaled only while the game computes the size. Measured on this build: about 426,000 bytes per
// slice (budget 209715200 * 1.65 * 2 -> 1624 slices); 400,000 is used as the lower bound to keep the result
// below the D3D12 limit of 2048 array slices.
static UINT64 __fastcall TerrainCacheHook(void* self, void* a2, void* a3, void* a4)
{
    BYTE* settings = ReadAt<BYTE*>(g_gameBase + kSettingsGlobal);
    const bool haveSettings = Readable(settings + 0xB0, 4) && Readable(settings + 0x164, 4);
    const UINT budget = haveSettings ? ReadAt<UINT>(settings + 0x164) : 0;
    const float factor = haveSettings ? ReadAt<float>(settings + 0xB0) : 0.0f;
    double scale = g_cfg.terrainCacheScale;
    if (scale > 1.0 && budget && factor > 0.0f) {
        const double minSliceBytes = 400000.0;
        const double maxScale = 2048.0 * minSliceBytes / ((double)budget * factor);
        if (scale > maxScale)
            scale = maxScale;
    }
    const bool scaled = haveSettings && scale > 1.0;
    if (scaled) {
        const float newFactor = (float)(factor * scale);
        memcpy(settings + 0xB0, &newFactor, 4);
    }
    UINT64 r = g_terrainCacheOrig(self, a2, a3, a4);
    if (scaled)
        memcpy(settings + 0xB0, &factor, 4);
    const UINT slices = VectorCount(static_cast<const BYTE*>(self) + 0x70, 4);
    g_terrainSlices = slices;
    Log("Terrain texture cache: budget %u, factor %.3f, scale %.2f -> %u slices", budget, factor, scaled ? scale : 1.0, slices);
    if (haveSettings && Readable(settings + 0x168, 4)) {
        const UINT meshBudget = g_meshBudgetBytes ? g_meshBudgetBytes : ReadAt<UINT>(settings + 0x168);
        Log("Terrain mesh cache: budget %u MB x factor %.3f = %u MB (game setting: %u MB)", meshBudget >> 20, factor,
            (UINT)((double)meshBudget * factor / 1048576.0), ReadAt<UINT>(settings + 0x168) >> 20);
    }
    return r;
}

static void InstallHooks(BYTE* base)
{
    const DWORD size = ImageSize(base);
    if (!size)
        return;
    g_gameBase = base;
    if (g_cfg.diagnostics || !g_cfg.shadowCascadeCulling) {
        InstallDetour(base, size, kModelDispatchHook, reinterpret_cast<void*>(&ModelDispatchHook), reinterpret_cast<void**>(&g_modelDispatchOrig));
        InstallDetour(base, size, kPropDispatchHook, reinterpret_cast<void*>(&PropDispatchHook), reinterpret_cast<void**>(&g_propDispatchOrig));
    }
    if (g_cfg.diagnostics || g_cfg.terrainCacheScale > 1.0f)
        InstallDetour(base, size, kTerrainCacheHook, reinterpret_cast<void*>(&TerrainCacheHook), reinterpret_cast<void**>(&g_terrainCacheOrig));
    if (g_textureBudgetBytes) {
        InstallDetour(base, size, kTextureBudgetHook, reinterpret_cast<void*>(&TextureBudgetHook), reinterpret_cast<void**>(&g_textureBudgetOrig));
        // The texture manager may exist already; then its budget was computed before the hook.
        const char* mode = "";
        if (BYTE* streamer = TextureStreamer(&mode))
            RaiseTextureBudget(streamer, "existing");
    }
}

// The game creates a D3D12 device at startup even when it then renders with DX11, so this DLL runs in both
// modes. Says which one engine.ini selects, because the pool and upload ring changes only matter in DX12.
static void LogDeviceType()
{
    static const wchar_t* const kRoots[] = {L"%USERPROFILE%\\Documents", L"%OneDrive%\\Documents", L"%OneDriveConsumer%\\Documents"};
    for (const wchar_t* root : kRoots) {
        wchar_t expanded[MAX_PATH], path[MAX_PATH];
        const DWORD n = ExpandEnvironmentStringsW(root, expanded, MAX_PATH);
        if (n == 0 || n > MAX_PATH || expanded[0] == L'%')
            continue;
        if (swprintf_s(path, L"%s\\Anno 1800\\config\\engine.ini", expanded) < 0)
            continue;
        HANDLE file = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
        if (file == INVALID_HANDLE_VALUE)
            continue;
        char text[2048] = {};
        DWORD read = 0;
        ReadFile(file, text, sizeof(text) - 1, &read, nullptr);
        CloseHandle(file);
        const char* key = strstr(text, "\"DeviceType\"");
        const char* open = key ? strchr(key + 12, '"') : nullptr;
        const char* close = open ? strchr(open + 1, '"') : nullptr;
        if (!close || close - open > 16)
            return;
        char value[17] = {};
        memcpy(value, open + 1, (size_t)(close - open - 1));
        Log("engine.ini DeviceType: %s%s", value,
            _stricmp(value, "DX12") == 0 ? "" : " (descriptor pools and upload rings are DX12 only; the shadow and terrain changes still apply)");
        return;
    }
}

// ---------------------------------------------------------------------------------------------------------
// D3D12CreateDevice wrapper (export ordinal 101: the game imports it by ordinal)

static volatile LONG g_patchedOnce = 0;

static void OnDeviceCreated(IUnknown* unknown)
{
    if (!g_cfg.enabled || InterlockedCompareExchange(&g_patchedOnce, 1, 0) != 0)
        return;
    ID3D12Device* dev = nullptr;
    if (FAILED(unknown->QueryInterface(IID_PPV_ARGS(&dev))))
        dev = nullptr;
    wchar_t exe[MAX_PATH];
    GetModuleFileNameW(nullptr, exe, MAX_PATH);
    Log("D3D12 device created by %ls, applying fix", exe);
    LogDeviceType();
    BYTE* base = reinterpret_cast<BYTE*>(GetModuleHandleW(nullptr));
    int n = ApplyPatches(base, dev);
    Log("Done: %d value(s) changed in memory.", n);

    if (n > 0 || g_textureBudgetBytes) {
        Log("Installing hooks:");
        InstallHooks(base);
    }

    // Timing check: the shadow culling buffers must not exist yet, or the new capacities apply only after a
    // renderer restart. CModelRenderer registers itself in a global (RVA 0x62BC6B0), buffer pointer at +0x8C0.
    if (n > 0 && ImageSize(base) > kModelRendererGlobal + 8) {
        BYTE* renderer = *reinterpret_cast<BYTE**>(base + kModelRendererGlobal);
        MEMORY_BASIC_INFORMATION mbi;
        const bool readable = renderer && VirtualQuery(renderer + 0x8C0, &mbi, sizeof(mbi)) && mbi.State == MEM_COMMIT;
        const void* cullInput = readable ? *reinterpret_cast<void**>(renderer + 0x8C0) : nullptr;
        Log("Model renderer %s; shadow culling buffers %s.", renderer ? "exists" : "not created yet",
            cullInput ? "ALREADY EXIST (new capacity only after the renderer is recreated)" : "not created yet (new capacity applies)");
    }
    if (dev)
        dev->Release();
}

extern "C" HRESULT WINAPI Proxy_D3D12CreateDevice(IUnknown* adapter, D3D_FEATURE_LEVEL minimumFeatureLevel, REFIID riid, void** device)
{
    ResolveReal();
    auto real = reinterpret_cast<PFN_D3D12_CREATE_DEVICE>(g_real[kCreateDevice]);
    if (!real)
        return E_NOTIMPL;
    HRESULT hr = real(adapter, minimumFeatureLevel, riid, device);
    if (SUCCEEDED(hr) && device && *device)
        OnDeviceCreated(static_cast<IUnknown*>(*device));
    return hr;
}

// ---------------------------------------------------------------------------------------------------------
// Offline self-test: rundll32 d3d12.dll,SelfTest <path to Anno1800.exe>
// Maps the exe as a read-only image (it is not executed), checks every patch site and applies the patches to
// that private copy, and creates a real D3D12 device through this proxy to exercise forwarding and the probe.

extern "C" void CALLBACK SelfTestW(HWND, HINSTANCE, LPWSTR cmdLine, int)
{
    wchar_t path[MAX_PATH] = {};
    if (cmdLine) {
        const wchar_t* p = cmdLine;
        while (*p == L' ' || *p == L'"')
            ++p;
        wcsncpy_s(path, p, _TRUNCATE);
        size_t len = wcslen(path);
        while (len && (path[len - 1] == L'"' || path[len - 1] == L' '))
            path[--len] = 0;
    }
    Log("=== Self-test (version %s), exe: %ls", FIX_VERSION, path);

    ID3D12Device* dev = nullptr;
    HRESULT hr = Proxy_D3D12CreateDevice(nullptr, D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&dev));
    Log("D3D12CreateDevice through the proxy: 0x%08lX", (unsigned long)hr);

    HMODULE image = LoadLibraryExW(path, nullptr, LOAD_LIBRARY_AS_IMAGE_RESOURCE);
    if (!image) {
        Log("Could not map %ls (error %lu)", path, GetLastError());
    } else {
        BYTE* base = reinterpret_cast<BYTE*>(reinterpret_cast<ULONG_PTR>(image) & ~static_cast<ULONG_PTR>(3));
        Log("Mapped image at %p (size 0x%lX); applying patches to this private copy:", base, ImageSize(base));
        int n = ApplyPatches(base, dev);
        Log("Self-test result: %d value(s) changed. Hook sites (installed on the mapped copy, never executed):", n);
        const DWORD size = ImageSize(base);
        void* unused = nullptr;
        InstallDetour(base, size, kModelDispatchHook, reinterpret_cast<void*>(&ModelDispatchHook), &unused);
        InstallDetour(base, size, kPropDispatchHook, reinterpret_cast<void*>(&PropDispatchHook), &unused);
        InstallDetour(base, size, kTerrainCacheHook, reinterpret_cast<void*>(&TerrainCacheHook), &unused);
        InstallDetour(base, size, kTextureBudgetHook, reinterpret_cast<void*>(&TextureBudgetHook), &unused);
        FreeLibrary(image);
    }
    if (dev)
        dev->Release();
    Log("=== Self-test finished");
}

// ---------------------------------------------------------------------------------------------------------

BOOL APIENTRY DllMain(HMODULE module, DWORD reason, LPVOID)
{
    if (reason == DLL_PROCESS_ATTACH) {
        g_self = module;
        DisableThreadLibraryCalls(module);
        InitializeCriticalSection(&g_logLock);
        InitializeCriticalSection(&g_statsLock);
        LoadConfigAndOpenLog();
        wchar_t exe[MAX_PATH];
        GetModuleFileNameW(nullptr, exe, MAX_PATH);
        Log("AnnoDescriptorFix %s loaded into %ls", FIX_VERSION, exe);
        Log("Settings: Enabled=%d TerrainNodeCacheMB=%u TextureBudgetMB=%u TerrainMeshCacheMB=%u TerrainPageCacheMB=%u "
            "TerrainCacheScale=%.2f UploadPoolScale=%.2f "
            "ModelShadowCullObjects=%u ModelShadowCullBatches=%u PropShadowCullMultiplier=%u ShadowCascadeCulling=%d CpuPoolSize=%u "
            "PermanentPoolExtra=%u MinPermanentPoolExtra=%u TransientToPermanent=%u Diagnostics=%d",
            (int)g_cfg.enabled, g_cfg.terrainNodeCacheMB, g_cfg.textureBudgetMB, g_cfg.terrainMeshCacheMB, g_cfg.terrainPageCacheMB,
            g_cfg.terrainCacheScale, g_cfg.uploadPoolScale,
            g_cfg.modelCullObjects,
            g_cfg.modelCullBatches, g_cfg.propCullMultiplier, (int)g_cfg.shadowCascadeCulling, g_cfg.cpuPoolSize, g_cfg.permanentExtra,
            g_cfg.minPermanentExtra, g_cfg.transientToPermanent, (int)g_cfg.diagnostics);
    } else if (reason == DLL_PROCESS_DETACH) {
        if (g_logFile != INVALID_HANDLE_VALUE) {
            CloseHandle(g_logFile);
            g_logFile = INVALID_HANDLE_VALUE;
        }
    }
    return TRUE;
}
