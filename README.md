# Anno 1800 DLL Flicker Fix (AnnoDescriptorFix)

Raises fixed-size limits in Anno 1800's renderer that cause terrain and shadow flicker in large games and, in DirectX 12, descriptor-pool crashes. `Anno1800.exe` is never modified on disk: a proxy `d3d12.dll` next to the exe changes a few constants in the game's code in memory at startup.

Supported: Anno 1800 build 2024-11-11 (v18.4.1412158). The terrain and shadow changes apply in DX11 and DX12, the pool and upload-ring changes only in DX12. The game creates a D3D12 device at startup in both modes, so the DLL loads either way; the log says which mode `engine.ini` selects.

## Status (2026-11-15): unproven

No setting in this DLL has produced a visible difference in any test so far.

- **DX11:** a save with 32 sessions (1,225 islands) does not flicker with the DLL switched off (`Enabled=0`), nor with any setting forced to an extreme (`ShadowCascadeCulling=0`, `TerrainMeshCacheMB=5`, `TerrainMeshCacheMB=0`). There is no DX11 flicker on the test machine to fix, so nothing here is needed on DX11.
- **DX12:** no flicker was seen with or without the DLL in the same save. The one measured effect is in the game's log: 313 `'Upload'` ring errors with the DLL off, none with it on.
- **The September flicker** (DX12, a different save) that started this project has not been reproduced since, so none of the changes could be checked against it.
- The explanations below come from reading the game's code. They describe real limits, but that any of them causes visible flicker is not shown. For the terrain mesh cache the measurements speak against it: see section 1.
- **Blurry island terrain with about 30 sessions loaded** (2026-11-14/15) is not caused by this DLL: it is the same with `Enabled=0`. 1.5.0 adds two limits that could cause it, items 7 and 8 below; untested.

## What it changes

| # | Limit | Game | Default here | Mode | Evidence |
|---|---|---:|---:|---|---|
| 1 | Terrain mesh cache budget | 30 MB × 1.05–1.75 | 512 MB × 1.05–1.75 | both | code analysis only; no visible effect in any test so far (see below) |
| 2 | Streamed terrain page cache | 90 MB | 1024 MB | both | code analysis only; it did not change the blurry terrain it was added for |
| 3 | Upload ring per render context | 400 / 300 / 160 / 40 / 100 MB | ×2 | DX12 | the game's own error log (69,327 overflow errors in 73 sessions) |
| 4 | Baked terrain texture cache | 812 slices | ×2 | both | "better" after 1.2 |
| 5 | Shadow culler capacity | 26,624 models, ~50,500 props | 65,536 models, props ×2 | both | never reached in any logged session (peaks 4,323 and 29,535) |
| 6 | Descriptor pools | 65,536 CPU, 499,968 permanent GPU | 524,288 CPU, +100,000 GPU | DX12 | the game's error log on 2026-07-03 (202,869 errors, then a crash) |
| 7 | Terrain node textures | 80 MB | 1600 MB | both | code analysis; candidate for the blurry terrain, untested |
| 8 | Texture streaming budget | 768 MB to about 3.3 GB | 8192 MB | both | code analysis; candidate for the blurry terrain, untested |

Items 7 and 8 were found by comparing with the `flicker-fix-main` launcher (an external tool that patches the running game), which raises both; the sites were then checked in the exe.

### 1. Terrain mesh cache (1.4)

The terrain keeps the vertex and index buffers of its nodes in an LRU cache (`0x1462BC758`). Before creating a buffer, `0x141EB98C0` makes room:

```
limit = settings[+0x168] * settings[+0xB0] (TerrainCacheSizeFactor, 1.05 - 1.75)
while (used + 4 * newBuffer > limit) {
    if (no released buffers are left to free)
        evict an LRU node: one without a baked texture if there is one, otherwise the list tail
    free a random released vertex buffer and a random released index buffer
}
```

`settings[+0x168]` is 30 MB in the settings constructor and was 25 MB at run time on the test machine, so the limit there was 41 MB. Nothing stops the evicted node from being on screen. Once the terrain in view needs more than the budget, visible nodes evict each other every frame, and a node has no mesh until it is rebuilt. The same code runs in DX11 and DX12.

The community flicker fixes (Flicker Fix, Another Flicker Fix, Powerfull Flicker Fix) empty the terrain meshes of several LOD levels on every island. That shrinks exactly what this cache holds, which is why they work, and why they need terrain quality on maximum.

The DLL replaces `mov eax, [r8+168h]` at `0x141EB98D9` with `mov eax, <budget>`. The multiplication by the view distance factor stays. Video memory is only used as far as the cache fills. Two other limits remain on the same cache and now take over: at most 2,000 cached nodes (`0x141EB9C9B`) and the baked texture slices (item 4).

**In-game test, 2026-11-14 (DX11, v1.4.0):** a save with 28 sessions loaded, 20 of them on the Kingsgrove map from the stress-test mod (1,164 island loads). No flicker at any zoom or while moving the camera. The log showed 57 MB of terrain meshes in use, above the game's 41 MB limit, so without the patch the cache would have been evicting.

**That is not proof that this patch removed the flicker, and the runs of 2026-11-15 speak against it for DX11:**

| Run (same 32-session save) | Mode | Fix | Terrain meshes | Flicker |
|---|---|---|---|---|
| `TerrainMeshCacheMB=0` | DX11 | on, mesh patch off | 25 of 41 MB | none |
| `Enabled=0` | DX11 | off entirely | not logged | none |
| defaults | DX12 | on | 17 of 844 MB | none |
| `Enabled=0` | DX12 | off entirely | not logged | none seen; 313 upload-ring errors in the game log |
| `ShadowCascadeCulling=0` | DX11 | on | 0 of 844 MB | none |
| `TerrainMeshCacheMB=5` | DX11 | on, limit 8 MB | 2 of 8 MB | none |

So this save does not flicker on DX11 in any configuration, including the DLL switched off and the 1.3 behaviour (`ShadowCascadeCulling=0`) switched back on.

The mesh cache never overflowed in any run, not even with the limit forced down to 8 MB, because a view needs very little: across all logged runs the cache held about 45 KB per terrain node, and a single view used 50 to 100 nodes, a few MB. The game's 41 MB therefore holds about 870 nodes, which matches its 812 baked texture slices. The cache only fills after touring many islands, and what it then evicts is terrain that is no longer in view. For visible nodes to evict each other, as described above, a single view would need more than about 800 nodes, and no test came anywhere near that. The mechanism exists in the code, but there is no evidence that it happens in play, so there is no evidence that this patch does anything useful.

### 2. Streamed terrain page cache (1.4.1)

The same test showed very blurry island terrain (everything else sharp). The mesh cache and the baked slices both had room, so the cause is elsewhere. The likely one:

Terrain nodes are baked from streamed page textures (`rd3d::CStreamedTexture`: tint, normal and other pages per island). Loaded pages live in a cache at `[terrain cache + 0xD8]` whose budget is a constant, `mov dword ptr [rdi+4], 5A00000h` at `0x141EB7AEB`: **90 MB for every island of every loaded session together**. The trim (`0x141DD3130`) never evicts a texture's coarsest page, and drops any other page that was not used in the current frame while the cache is over budget. With many sessions loaded the coarsest pages alone can use the budget up. Detail pages are then thrown away right after use and must be read from disk again, at most one request per streamed texture every two frames (`0x141DCFCD0`). A node whose page is not there is baked from the coarsest page (`0x141DA56C0`, re-baked when the page arrives), so the terrain stays blurry for as long as the pages keep coming and going.

The DLL changes the constant, and also sets the budget on the live cache if it was created before the patch. This is from code analysis only.

**Result, 2026-11-15:** the blur did not change with 1.4.1, and not with `TerrainMeshCacheMB=0` either. In those runs the page cache peaked at 53 MB in 111 pages, below even the game's 90 MB, so this cache was not the cause. The setting stays because the limit is real and nothing else scales it, but it has no demonstrated effect. The blurry terrain is not caused by the DLL: it is the same with `Enabled=0`, the same on DX12, and gone in a save without the 20 Kingsgrove test sessions. It is something in the game that gives out with about 30 sessions (1,225 islands) loaded; what exactly is not known.

### 3. Upload rings (1.4, DX12)

Each render context owns a ring of upload memory (`rd3d::CDynamicResourcePool12`, name `Upload`), sized in the context setup at `0x141D69DF0`. Mapping a dynamic buffer (`0x141D5EF20`) takes the *whole buffer size* from the ring. When the ring is full, `Allocate` (`0x141D60500`) logs

```
rd3d::CDynamicResourcePool12::Allocate: Increase the size of the dynamic resource pool 'Upload'!
```

and returns null. The caller then drops what it was doing for that frame. For the shadow cullers that means no culled shadows that frame (`0x141ED70B7`: map failed → return false).

This also explains why 1.1–1.3 could make things worse: they raised the model cull buffer from 26,624 to 262,144 objects and the prop buffer five-fold, and both are taken from the ring in full every frame (about 38 MB instead of 6 MB). The 2025 logs show 1–24 overflow errors per affected session; with 1.3 installed, sessions on 2026-10-03, -04 and -10 show 2,661, 3,145 and 63,136. Since 1.4 the cull buffers are only modestly larger than the game's (about 13 MB per frame) and the rings are doubled.

Measured on 2026-11-15 in DX12 with the same save: 313 of these errors in a run with `Enabled=0` (32 sessions), none in a run with the fix on (39 sessions). This is the one change with a measured effect so far. No flicker was seen in either run.

### 4. Baked terrain texture cache

Terrain materials are baked into a fixed-size texture-array cache (`0x141EBA720`). Its slice count is `budget (settings+0x164) × factor (settings+0xB0) / bytes per slice`. `TerrainCacheScale` multiplies the factor while the game computes that size; the result is capped below D3D12's 2048-slice limit.

### 5. Shadow culling capacity

The shadow pass culls shadow casters on the GPU (`shaders/fx/model_culler.fx`, `prop_culler.fx`). If the per-frame list is larger than the buffer, the dispatch (`0x141ED6E90`, props `0x141F087A0`) returns false and all culled shadows are skipped for the frame, without a log message. The game always creates the "small" model buffers (26,624 objects, 6,144 batches); the prop capacity comes from a settings formula with a "double" flag the game never sets.

No logged session came near even the game's own limits, so this is headroom for very large cities, not the cause of the flicker seen so far.

`ShadowCascadeCulling=0` (the 1.3 default) turns off the shader's per-cascade test. It made the flicker worse and is off by default again; the DLL no longer touches the flag unless the setting is 0.

### 6. Descriptor pools (DX12)

| Pool | Size | Set at (RVA) |
|---|---:|---|
| CPU CBV/SRV/UAV pool, per render context | 65,536 | `0x1D6A014` |
| Shader-visible heap | 999,968 | `0x1D543EE` |
| └ permanent part | 499,968 | `0x1D5449A` |
| └ per-frame (transient) part, 6 slices | 500,000 | `0x1D6A1AC`–`0x1D6A1D8` |

When a pool is full the game logs `Increase the size of the ... descriptor pool` and keeps allocating: the CPU pool wraps around and overwrites live descriptors, the permanent pool runs into the per-frame region. The DLL raises the CPU pool, and grows the heap and permanent pool if the GPU accepts a larger heap. Otherwise (an RTX 4090 rejects heaps above 1,000,000) it moves 100,000 descriptors from the first per-frame slice to the permanent pool.

### 7. Terrain node textures (1.5)

A second cache of the terrain object (`[0x1462BC758] + 0xC0`: `+0x20` enabled, `+0x24` bytes in use) holds textures per terrain node. Its trim function (`0x14F9937F0`, in the `.text1` section, reached through a jump at `0x141DDCA80`) removes entries while more than `cmp dword ptr [rdi+24h], 5000000h` is in use: **80 MB for every island of every loaded session together**. A node whose textures were removed is drawn from coarser data, which would show as blurry ground while models, props and water stay sharp. The DLL changes both compares of that limit (`0x14F993842`, `0x14F993926`). The compare is signed 32-bit, so the setting stops at 2047 MB.

### 8. Texture streaming budget (1.5)

The texture manager (`[0x1462BC750]`, its streaming part at `+0x50`) keeps track of all resident texture memory (`+0xE0`) against two watermarks (`+0xF0` low, `+0xF8` high). Above the low one, `0x141DEC6F0` drops the sharpest mip level of textures that were not used lately; above the high one it drops more and stops loading detail. `0x141DEC590` sets them:

```
high = max( uint32(0.3 x adapter memory), (3 - texture setting) x 512 MB + 256 MB )
low  = 2/3 x high
```

The cast to 32 bits (`mov edx, edx` at `0x141DEC627`) wraps for cards above about 13.6 GB: a 16 GB card gets 1,792 MB, a 24 GB card 3,276 MB instead of 7,372 MB. On DX11 the game also logs `Failed querying GPU infos` at every start, and then only the minimum applies (1,792 MB at the highest texture setting).

The DLL hooks `0x141DEC590` and, after the game has computed the budget, raises the high watermark to `TextureBudgetMB` and the low one to 2/3 of it. It never lowers them. If the texture manager existed before the hook, the value is applied to the live object, and the 10-second log does the same if it finds a lower value.

## Reading the log

`Bin\Win64\AnnoDescriptorFix.log` is appended across game starts (reset above 4 MB). With `Diagnostics=1`, every 10 seconds (the streamed-pages numbers below only show the format, they are not measured):

```
Model shadows: peak 770 / 65536 objects (1%), 310 / 16384 batches; of 1600 passes 0 over capacity, 0 dropped although they fit (totals 0 / 0)
Prop shadows: peak 28900 / 101068 objects (28%), 320 / 9624 batches; of 1600 passes 0 over capacity, 0 dropped although they fit (totals 0 / 0)
Terrain: meshes 57 / 844 MB (6%); baked ground textures 404 of 1624 slices free; streamed pages 310 / 1024 MB (30%) in 2900 pages; node textures 75 / 1600 MB (4%)
Textures (DX11): 2900 MB resident; detail dropped above 5461 MB, no more loaded above 8192 MB (35%)
```

- **over capacity**: the list did not fit and the pass was skipped. Raise the capacity.
- **dropped although they fit**: the pass failed for another reason, in DX12 a full upload ring (check the game's log for the `'Upload'` error). Raise `UploadPoolScale`.
- **meshes** near 100%: the mesh cache is too small again and will flicker. Raise `TerrainMeshCacheMB`.
- **slices free** at 0: the baked texture cache is full. Raise `TerrainCacheScale`.
- **streamed pages** near 100%: detail pages are being thrown away and reloaded, terrain turns blurry. Raise `TerrainPageCacheMB`.
- **node textures** at or above the game's 80 MB, with terrain sharp at 1600 and blurry with `TerrainNodeCacheMB=0`: this limit caused the blur.
- **Textures** resident above the game's budget (the line at startup says which value the game computed): the streamer was dropping detail. Same test with `TextureBudgetMB=0`.

## Settings (`AnnoDescriptorFix.ini`)

| Key | Default | Meaning |
|---|---:|---|
| `Enabled` | 1 | 0 = pass-through only |
| `TerrainMeshCacheMB` | 512 | Terrain mesh cache budget before the view distance factor (game: 30). 0 = leave, max 1024 |
| `TerrainPageCacheMB` | 1024 | Streamed terrain page cache for all loaded islands (game: 90). 0 = leave, max 3072 |
| `TerrainNodeCacheMB` | 1600 | Terrain node textures for all loaded islands (game: 80). 0 = leave, max 2047 |
| `TextureBudgetMB` | 8192 | Texture streaming budget (game: 768 MB to about 3.3 GB). Only raised, never lowered. Keep it well below the graphics card's memory. 0 = leave |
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

Call it as `SelfTest`, not `SelfTestW`: rundll32 only passes a Unicode path when it finds the `W` variant itself. It maps the exe read-only (it doesn't run it), checks and patches that private copy, and creates a real D3D12 device through the proxy. The results go to `out\AnnoDescriptorFix.log`. Expected: the second `Patch sites:` line says `found` for every group (the first one is for rundll32 itself and says `NOT FOUND`), then the values written, then `Self-test result: 21 value(s) changed` and four hook sites, including `texture streaming budget`.

## Install

Copy `out\d3d12.dll` and `out\AnnoDescriptorFix.ini` into `...\Anno 1800\Bin\Win64\`, then start the game. For the DX12 parts, `Documents\Anno 1800\config\engine.ini` must say `"DeviceType": "DX12"`.

Check `Bin\Win64\AnnoDescriptorFix.log`: it should list `terrain mesh cache budget: 30 MB -> 512 MB`, the page cache, the upload rings, then `Done: N value(s) changed in memory.`

## Uninstall

Delete `d3d12.dll`, `AnnoDescriptorFix.ini` and `AnnoDescriptorFix.log` from `Bin\Win64`.

## Repository layout

| Path | Contents |
|---|---|
| `src\` | `dllmain.cpp` (the fix), `stubs.asm` and `exports.def` (forwarding to the real `d3d12.dll`) |
| `build.bat` | Builds `out\d3d12.dll` |
| `AnnoDescriptorFix.ini` | Default settings; copied to `out\` by the build |
| `out\` | The current build. Only the DLL and the ini are tracked |
| `tools\exe_analysis\` | Scripts the patch sites were found with; see `tools\README.md` for how to update the fix after a game patch |
| `tools\stress_test_mod\` | Generator for the 20-session stress-test mod |
| `backup_v1.3.0\` | Source, settings and DLL of 1.3.0, from before the project was in git |

## Version history

- **1.5.0** Terrain node texture limit (`TerrainNodeCacheMB`) and texture streaming budget (`TextureBudgetMB`), both against the blurry terrain with many sessions and both logged every 10 s. `build.bat` finds Visual Studio installs that vswhere reports as incomplete.
- **1.4.2** `TerrainMeshCacheMB` may be set below the game's value, to force the cache to overflow as a test. No other change.
- **1.4.1** Streamed terrain page cache budget (blurry terrain with many sessions); log line for it; removed two per-frame counters from the log that read as zero.
- **1.4.0** Terrain mesh cache budget (the flicker); DX12 upload rings; shadow cull buffers reduced; `ShadowCascadeCulling` back to 1.
- **1.3.0** `ShadowCascadeCulling=0` by default (made flicker worse); log appends.
- **1.2.0** Baked terrain texture cache scale; prop culler multiplier; diagnostics.
- **1.1.0** Shadow culler capacities.
- **1.0.0** Descriptor pools.

## Caveats

- The fix changes a few constants and one instruction in the game's code **in memory** while it runs. Denuvo could object to that. If the game crashes at startup with the DLL present, delete it.
- Only the build listed above is patched. After a game update the DLL does nothing until the sites are updated.
- Another tool that also ships a `d3d12.dll` in `Bin\Win64` would conflict. ReShade usually uses `dxgi.dll`, which is fine.
- The real DLL's data export `D3D12DeviceRemovedExtendedData` (ordinal 108) is replaced by a placeholder. The game doesn't use it.
- Extra memory at the defaults, all of it only as far as the caches actually fill: up to about 900 MB of video memory for terrain meshes (in practice bounded by the 2,000-node limit) up to 1 GB for streamed terrain pages, up to 1.6 GB for terrain node textures and up to 8 GB of streamed textures; in DX12 about 1.2 GB of system memory for the upload rings and about 16 MB per render context for CPU descriptors.
