# AnnoDescriptorFix

Raises fixed-size limits in Anno 1800's renderer that cause flicker in large games and, in DirectX 12, descriptor-pool crashes. `Anno1800.exe` is never modified on disk: a proxy `d3d12.dll` next to the exe changes a few constants in the game's code in memory at startup.

Supported: Anno 1800 build 2024-11-11 (v18.4.1412158). The terrain and shadow changes apply in DX11 and DX12, the pool and upload-ring changes only in DX12. The game creates a D3D12 device at startup in both modes, so the DLL loads either way; the log says which mode `engine.ini` selects.

## What it changes

| # | Limit | Game | Default here | Mode | Evidence |
|---|---|---:|---:|---|---|
| 1 | Terrain mesh cache budget | 30 MB × 1.05–1.75 | 512 MB × 1.05–1.75 | both | code analysis; matches what the community flicker-fix mods work around; not yet confirmed in game |
| 2 | Upload ring per render context | 400 / 300 / 160 / 40 / 100 MB | ×2 | DX12 | the game's own error log (69,327 overflow errors in 73 sessions) |
| 3 | Baked terrain texture cache | 812 slices | ×2 | both | "better" after 1.2 |
| 4 | Shadow culler capacity | 26,624 models, ~50,500 props | 65,536 models, props ×2 | both | never reached in any logged session (peaks 4,323 and 29,535) |
| 5 | Descriptor pools | 65,536 CPU, 499,968 permanent GPU | 524,288 CPU, +100,000 GPU | DX12 | the game's error log on 2026-07-03 (202,869 errors, then a crash) |

### 1. Terrain mesh cache (new in 1.4)

The terrain keeps the vertex and index buffers of its nodes in an LRU cache (`0x1462BC758`). Before creating a buffer, `0x141EB98C0` makes room:

```
limit = settings[+0x168] (31,457,280) * settings[+0xB0] (TerrainCacheSizeFactor, 1.05 - 1.75)
while (used + 4 * newBuffer > limit) {
    if (no released buffers are left to free)
        evict an LRU node: one without a baked texture if there is one, otherwise the list tail
    free a random released vertex buffer and a random released index buffer
}
```

Nothing stops the evicted node from being on screen. Once the terrain in view needs more than the budget, visible nodes evict each other every frame, and a node has no mesh until it is rebuilt. That fits the symptom (shadows and sometimes ground flicker, mostly when a lot of detailed terrain is in view), but it has not been confirmed in game yet: the `Terrain meshes:` log line is there to do that. The same code runs in DX11 and DX12.

The community flicker fixes (Flicker Fix, Another Flicker Fix, Powerfull Flicker Fix) empty the terrain meshes of several LOD levels on every island. That shrinks exactly what this cache holds, which is why they work, and why they need terrain quality on maximum.

The DLL replaces `mov eax, [r8+168h]` at `0x141EB98D9` with `mov eax, <budget>`. The multiplication by the view distance factor stays. Video memory is only used as far as the cache fills.

### 2. Upload rings (new in 1.4, DX12)

Each render context owns a ring of upload memory (`rd3d::CDynamicResourcePool12`, name `Upload`), sized in the context setup at `0x141D69DF0`. Mapping a dynamic buffer (`0x141D5EF20`) takes the *whole buffer size* from the ring. When the ring is full, `Allocate` (`0x141D60500`) logs

```
rd3d::CDynamicResourcePool12::Allocate: Increase the size of the dynamic resource pool 'Upload'!
```

and returns null. The caller then drops what it was doing for that frame. For the shadow cullers that means no culled shadows that frame (`0x141ED70B7`: map failed → return false).

This also explains why 1.1–1.3 could make things worse: they raised the model cull buffer from 26,624 to 262,144 objects and the prop buffer five-fold, and both are taken from the ring in full every frame (about 38 MB instead of 6 MB). The 2025 logs show 1–24 overflow errors per affected session; with 1.3 installed, sessions on 2026-10-03, -04 and -10 show 2,661, 3,145 and 63,136. Since 1.4 the cull buffers are only modestly larger than the game's (about 13 MB per frame) and the rings are doubled.

### 3. Baked terrain texture cache

Terrain materials are baked into a fixed-size texture-array cache (`0x141EBA720`). Its slice count is `budget (settings+0x164) × factor (settings+0xB0) / bytes per slice`. `TerrainCacheScale` multiplies the factor while the game computes that size; the result is capped below D3D12's 2048-slice limit.

### 4. Shadow culling capacity

The shadow pass culls shadow casters on the GPU (`shaders/fx/model_culler.fx`, `prop_culler.fx`). If the per-frame list is larger than the buffer, the dispatch (`0x141ED6E90`, props `0x141F087A0`) returns false and all culled shadows are skipped for the frame, without a log message. The game always creates the "small" model buffers (26,624 objects, 6,144 batches); the prop capacity comes from a settings formula with a "double" flag the game never sets.

No logged session came near even the game's own limits, so this is headroom for very large cities, not the cause of the flicker seen so far.

`ShadowCascadeCulling=0` (the 1.3 default) turns off the shader's per-cascade test. It made the flicker worse and is off by default again; the DLL no longer touches the flag unless the setting is 0.

### 5. Descriptor pools (DX12)

| Pool | Size | Set at (RVA) |
|---|---:|---|
| CPU CBV/SRV/UAV pool, per render context | 65,536 | `0x1D6A014` |
| Shader-visible heap | 999,968 | `0x1D543EE` |
| └ permanent part | 499,968 | `0x1D5449A` |
| └ per-frame (transient) part, 6 slices | 500,000 | `0x1D6A1AC`–`0x1D6A1D8` |

When a pool is full the game logs `Increase the size of the ... descriptor pool` and keeps allocating: the CPU pool wraps around and overwrites live descriptors, the permanent pool runs into the per-frame region. The DLL raises the CPU pool, and grows the heap and permanent pool if the GPU accepts a larger heap. Otherwise (an RTX 4090 rejects heaps above 1,000,000) it moves 100,000 descriptors from the first per-frame slice to the permanent pool.

## Reading the log

`Bin\Win64\AnnoDescriptorFix.log` is appended across game starts (reset above 4 MB). With `Diagnostics=1`, every 10 seconds:

```
Model shadows: peak 4100 / 65536 objects (6%), 230 / 16384 batches; of 1600 passes 0 over capacity, 0 dropped although they fit (totals 0 / 0)
Prop shadows: peak 29000 / 101068 objects (28%), 630 / 9624 batches; of 1600 passes 0 over capacity, 0 dropped although they fit (totals 0 / 0)
Terrain meshes: 310 / 844 MB (36%), 5200 buffers requested, 40 of them created new; baked ground textures: 900 of 1624 slices free
```

- **over capacity**: the list did not fit and the pass was skipped. Raise the capacity.
- **dropped although they fit**: the pass failed for another reason, in DX12 a full upload ring (check the game's log for the `'Upload'` error). Raise `UploadPoolScale`.
- **Terrain meshes** near 100% with many buffers "created new" while the camera stands still: the mesh cache is still too small. Raise `TerrainMeshCacheMB`.
- **slices free** at 0: the baked texture cache is full. Raise `TerrainCacheScale`.

## Settings (`AnnoDescriptorFix.ini`)

| Key | Default | Meaning |
|---|---:|---|
| `Enabled` | 1 | 0 = pass-through only |
| `TerrainMeshCacheMB` | 512 | Terrain mesh cache budget before the view distance factor (game: 30). 0 = leave, max 1024 |
| `TerrainCacheScale` | 2.0 | Baked terrain texture cache multiplier, capped below 2048 slices |
| `UploadPoolScale` | 2.0 | DX12 upload ring multiplier, 1–4, one ring at most 1 GB. 2.0 costs about 1.2 GB of system memory |
| `ModelShadowCullObjects` | 65536 | Shadow-casting model instances per frame (game: 26624). 48 bytes each from the upload ring per frame |
| `ModelShadowCullBatches` | 16384 | Shadow draw batches per frame (game: 6144) |
| `PropShadowCullMultiplier` | 2 | Prop shadow culler capacity: 1 (game), 2 (built-in doubling), 3, 5, 9. 96 bytes per object per frame |
| `ShadowCascadeCulling` | 1 | 0 turns off the shader's per-cascade culling test. For testing only |
| `Diagnostics` | 1 | Log shadow culling and terrain cache load every 10 s |
| `CpuPoolSize` | 524288 | CPU descriptor pool per render context (game: 65536; 6 contexts) |
| `PermanentPoolExtra` | 500000 | Extra permanent GPU descriptors via a larger heap (halved until the GPU accepts it) |
| `MinPermanentPoolExtra` | 100000 | Below this, use the fallback |
| `TransientToPermanent` | 100000 | Fallback: moved from per-frame slice 0 to the permanent pool (max 200000) |
| `Log` | 1 | Write `AnnoDescriptorFix.log` |

## Build

Needs Visual Studio with the C++ x64 tools. Run `build.bat`. The output is `out\d3d12.dll` and `out\AnnoDescriptorFix.ini`.

## Self-test (optional, doesn't start the game)

```
rundll32.exe out\d3d12.dll,SelfTest "F:\SteamLibrary\steamapps\common\Anno 1800\Bin\Win64\Anno1800.exe"
```

Call it as `SelfTest`, not `SelfTestW`: rundll32 only passes a Unicode path when it finds the `W` variant itself. It maps the exe read-only (it doesn't run it), checks and patches that private copy, and creates a real D3D12 device through the proxy. The results go to `out\AnnoDescriptorFix.log`. Expected: every group in the `Patch sites:` line says `found`, then the values written, then `Self-test result: 18 value(s) changed`.

## Install

Copy `out\d3d12.dll` and `out\AnnoDescriptorFix.ini` into `...\Anno 1800\Bin\Win64\`, then start the game. For the DX12 parts, `Documents\Anno 1800\config\engine.ini` must say `"DeviceType": "DX12"`.

Check `Bin\Win64\AnnoDescriptorFix.log`: it should list `terrain mesh cache budget: 30 MB -> 512 MB`, the upload rings, then `Done: N value(s) changed in memory.`

## Uninstall

Delete `d3d12.dll`, `AnnoDescriptorFix.ini` and `AnnoDescriptorFix.log` from `Bin\Win64`.

## Caveats

- The fix changes a few constants and one instruction in the game's code **in memory** while it runs. Denuvo could object to that. If the game crashes at startup with the DLL present, delete it.
- Only the build listed above is patched. After a game update the DLL does nothing until the sites are updated.
- Another tool that also ships a `d3d12.dll` in `Bin\Win64` would conflict. ReShade usually uses `dxgi.dll`, which is fine.
- The real DLL's data export `D3D12DeviceRemovedExtendedData` (ordinal 108) is replaced by a placeholder. The game doesn't use it.
- Extra memory at the defaults: up to about 900 MB of video memory for terrain meshes (only as far as the cache fills), about 1.2 GB of system memory for the upload rings in DX12, about 16 MB per render context for CPU descriptors.
- `backup_v1.3.0\` holds the previous source, settings and DLL.
