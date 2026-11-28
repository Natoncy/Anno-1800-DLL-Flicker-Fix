# Anno 1800 DLL Flicker Fix

Raises fixed-size limits in Anno 1800's renderer that cause terrain and shadow flicker and blurry terrain in large games and, in DirectX 12, descriptor-pool crashes. `Anno1800.exe` is never modified on disk: a proxy `d3d12.dll` next to the exe changes a few constants in the game's code in memory at startup.

Supported: Anno 1800 build 2024-11-11 (v18.4.1412158). The terrain and shadow changes apply in DX11 and DX12, the pool and upload-ring changes only in DX12. The game creates a D3D12 device at startup in both modes, so the DLL loads either way. The DLL writes no files.

## Status

**Blurry island terrain with about 30 sessions loaded is fixed** (DX11, confirmed in game). A diagnostic run showed the terrain node textures (item 7) at 872 MB in use against the game's limit of 80 MB, and the game's texture streaming budget (item 8) at 3,145 MB with 2,647 MB resident, above the game's own threshold for dropping detail (2,097 MB). Which of the two removed the blur was not separated; both stay on.

Flicker:

- **DX11:** a save with 32 sessions (1,225 islands) does not flicker without the DLL, nor with any of its limits forced to an extreme. There is no DX11 flicker on the test machine to fix.
- **DX12:** no flicker was seen with or without the DLL in the same save. The one measured effect is in the game's log: 313 `'Upload'` ring errors without the DLL, none with it.
- The flicker that started this project (DX12, a different save) has not been reproduced since, so none of the changes could be checked against it.
- The explanations below come from reading the game's code. They describe real limits, but that any of them causes visible flicker is not shown. For the terrain mesh cache the measurements speak against it: see section 1.

**Known issue in DX12** (RTX 4090, not seen in DX11):

- the sea over an island's square area is darker than the open sea, with a sharp straight edge where the island area ends;
- thin dark lines on a regular diagonal grid across the island terrain.

The ocean shader (`water_ocean.fx`) blends in the sea floor seen through the water, and only island areas have a sea floor. A darker island area therefore means the island's underwater terrain is drawn too dark. The grid lines are most likely terrain node borders. Both point at terrain textures, but which change causes them (if any: the same save has not been checked in DX12 without the DLL) is not known. The game log of that run has no pool overflow (`Increase the size of ...`). Its three `CTexture12::CreateViews: CreateShaderResourceView failed!` errors each follow a texture missing from a mod, and are not the cause.

## What it changes

| # | Limit | Game | Here | Mode | Evidence |
|---|---|---:|---:|---|---|
| 1 | Terrain mesh cache budget | 30 MB × 1.05–1.75 | 512 MB × 1.05–1.75 | both | code analysis only; no visible effect in any test (see below) |
| 2 | Streamed terrain page cache | 90 MB | 1,024 MB | both | code analysis only; it did not change the blurry terrain it was added for |
| 3 | Upload ring per render context | 400 / 300 / 160 / 40 / 100 MB | ×2 | DX12 | the game's own error log (69,327 overflow errors in 73 sessions) |
| 4 | Baked terrain texture cache | 812 slices | ×2, capped below 2,048 | both | reported as better in game |
| 5 | Shadow culler capacity | 26,624 models, 6,144 batches, ~50,500 props | 65,536 models, 16,384 batches, props ×2 | both | never reached in any logged session (peaks 4,323 and 29,535) |
| 6 | Descriptor pools | 65,536 CPU, 499,968 permanent GPU | 524,288 CPU, +100,000 to +500,000 GPU | DX12 | the game's error log (202,869 errors, then a crash) |
| 7 | Terrain node textures | 80 MB | 1,600 MB | both | blurry terrain gone with 7 and 8 together; 872 MB in use where the game allows 80 |
| 8 | Texture streaming budget | 768 MB to about 3.3 GB | a third of the graphics card's memory | both | blurry terrain gone with 7 and 8 together; game budget 3,145 MB on the test machine |

All values are fixed in the DLL except the texture streaming budget (see Settings). Items 7 and 8 were found by comparing with the `flicker-fix-main` launcher (an external tool that patches the running game), which raises both; the sites were then checked in the exe.

### 1. Terrain mesh cache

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

**Measurements:** with 28 sessions loaded (1,164 island loads) there was no flicker at any zoom, and 57 MB of terrain meshes were in use, above the game's 41 MB limit. That is not proof that the patch removed anything: the same 32-session save shows no flicker in DX11 without the DLL either, nor with the mesh limit forced down to 8 MB.

The cache never overflowed in any run, not even at 8 MB, because a view needs very little: across all logged runs the cache held about 45 KB per terrain node, and a single view used 50 to 100 nodes, a few MB. The game's 41 MB therefore holds about 870 nodes, which matches its 812 baked texture slices. The cache only fills after touring many islands, and what it then evicts is terrain that is no longer in view. For visible nodes to evict each other, a single view would need more than about 800 nodes, and no test came anywhere near that. The mechanism exists in the code, but there is no evidence that it happens in play.

### 2. Streamed terrain page cache

Terrain nodes are baked from streamed page textures (`rd3d::CStreamedTexture`: tint, normal and other pages per island). Loaded pages live in a cache at `[terrain cache + 0xD8]` whose budget is a constant, `mov dword ptr [rdi+4], 5A00000h` at `0x141EB7AEB`: **90 MB for every island of every loaded session together**. The trim (`0x141DD3130`) never evicts a texture's coarsest page, and drops any other page that was not used in the current frame while the cache is over budget. With many sessions loaded the coarsest pages alone can use the budget up. Detail pages are then thrown away right after use and must be read from disk again, at most one request per streamed texture every two frames (`0x141DCFCD0`). A node whose page is not there is baked from the coarsest page (`0x141DA56C0`, re-baked when the page arrives).

The DLL changes the constant, and also sets the budget on the live cache if it was created before the patch. In the blurry-terrain runs the page cache peaked at 53 MB in 111 pages, below even the game's 90 MB, so this cache was not the cause of the blur. The change stays because the limit is real and nothing else scales it, but it has no demonstrated effect.

### 3. Upload rings (DX12)

Each render context owns a ring of upload memory (`rd3d::CDynamicResourcePool12`, name `Upload`), sized in the context setup at `0x141D69DF0`. Mapping a dynamic buffer (`0x141D5EF20`) takes the *whole buffer size* from the ring. When the ring is full, `Allocate` (`0x141D60500`) logs

```
rd3d::CDynamicResourcePool12::Allocate: Increase the size of the dynamic resource pool 'Upload'!
```

and returns null. The caller then drops what it was doing for that frame. For the shadow cullers that means no culled shadows that frame (`0x141ED70B7`: map failed → return false).

The shadow cull buffers (item 5) are taken from the ring in full every frame, so making them very large fills the ring: cull buffers ten times the game's size produced thousands of these errors per session. They are therefore only modestly larger than the game's (about 13 MB per frame), and the rings are doubled. In the same save, 313 of these errors without the DLL (32 sessions), none with it (39 sessions).

### 4. Baked terrain texture cache

Terrain materials are baked into a fixed-size texture-array cache (`0x141EBA720`). Its slice count is `budget (settings+0x164) × factor (settings+0xB0) / bytes per slice`. A hook doubles the factor while the game computes that size; the result is capped below D3D12's 2048-slice limit.

### 5. Shadow culling capacity

The shadow pass culls shadow casters on the GPU (`shaders/fx/model_culler.fx`, `prop_culler.fx`). If the per-frame list is larger than the buffer, the dispatch (`0x141ED6E90`, props `0x141F087A0`) returns false and all culled shadows are skipped for the frame, without a log message. The game always creates the "small" model buffers (26,624 objects, 6,144 batches); the prop capacity comes from a settings formula with a "double" flag the game never sets. The DLL sets that flag.

No logged session came near even the game's own limits, so this is headroom for very large cities. Turning off the shader's per-cascade test was tried and made flicker worse; the DLL leaves it to the game.

### 6. Descriptor pools (DX12)

| Pool | Size | Set at (RVA) |
|---|---:|---|
| CPU CBV/SRV/UAV pool, per render context | 65,536 | `0x1D6A014` |
| Shader-visible heap | 999,968 | `0x1D543EE` |
| └ permanent part | 499,968 | `0x1D5449A` |
| └ per-frame (transient) part, 6 slices | 500,000 | `0x1D6A1AC`–`0x1D6A1D8` |

When a pool is full the game logs `Increase the size of the ... descriptor pool` and keeps allocating: the CPU pool wraps around and overwrites live descriptors, the permanent pool runs into the per-frame region. The DLL raises the CPU pool, and grows the heap and permanent pool by up to 500,000 (halved down to 100,000) if the GPU accepts a larger heap. Otherwise (an RTX 4090 rejects heaps above 1,000,000) it moves 100,000 descriptors from the first per-frame slice to the permanent pool.

### 7. Terrain node textures

A second cache of the terrain object (`[0x1462BC758] + 0xC0`: `+0x20` enabled, `+0x24` bytes in use) holds textures per terrain node. Its trim function (`0x14F9937F0`, in the `.text1` section, reached through a jump at `0x141DDCA80`) removes entries while more than `cmp dword ptr [rdi+24h], 5000000h` is in use: **80 MB for every island of every loaded session together**. A node whose textures were removed is drawn from coarser data, which shows as blurry ground while models, props and water stay sharp. The DLL changes both compares of that limit (`0x14F993842`, `0x14F993926`). The compare is signed 32-bit, so the limit cannot go above 2047 MB.

### 8. Texture streaming budget

The texture manager (`[0x1462BC750]`, its streaming part at `+0x50`) keeps track of all resident texture memory (`+0xE0`) against two watermarks (`+0xF0` low, `+0xF8` high). Above the low one, `0x141DEC6F0` drops the sharpest mip level of textures that were not used lately; above the high one it drops more and stops loading detail. `0x141DEC590` sets them:

```
high = max( uint32(0.3 x adapter memory), (3 - texture setting) x 512 MB + 256 MB )
low  = 2/3 x high
```

The cast to 32 bits (`mov edx, edx` at `0x141DEC627`) wraps for cards above about 13.6 GB: a 16 GB card gets 1,792 MB, a 24 GB card 3,276 MB instead of 7,372 MB. On DX11 the game also logs `Failed querying GPU infos` at every start, and then only the minimum applies (1,792 MB at the highest texture setting).

The DLL hooks `0x141DEC590` and, after the game has computed the budget, raises the high watermark to the budget and the low one to 2/3 of it. It never lowers them. If the texture manager existed before the hook, the value is applied to the live object once when the hooks are installed.

The budget is a third of the own memory of the largest graphics card, read through DXGI (the game itself fails to read it on DX11), in whole MB: 8,046 MB on a 24 GB card. The game renders on its fastest adapter, which is normally the one with the most memory; integrated graphics are left out that way.

## Settings

`d3d12_Anno1800DLLFlickerFix.ini` next to the DLL is optional and has one key:

| Key | Default | Meaning |
|---|---:|---|
| `TextureBudgetMB` | 0 | Texture streaming budget in MB. 0 = automatic, a third of the graphics card's own memory. Only ever raised above the game's own value. Max 65536 |

Everything else is fixed in the DLL (see the table under "What it changes"). To switch the fix off, remove `d3d12.dll`.

## Build

Needs Visual Studio with the C++ x64 tools. Run `build.bat`. The output is `out\d3d12.dll` and `out\d3d12_Anno1800DLLFlickerFix.ini`.

## Self-test (optional, doesn't start the game)

```
rundll32.exe out\d3d12.dll,SelfTest "F:\SteamLibrary\steamapps\common\Anno 1800\Bin\Win64\Anno1800.exe"
```

Call it as `SelfTest`, not `SelfTestW`: rundll32 only passes a Unicode path when it finds the `W` variant itself. It maps the exe read-only (it doesn't run it), checks and patches that private copy, and creates a real D3D12 device through the proxy. The results go to `out\AnnoDescriptorFix.log`. Expected: the second `Patch sites:` line says `found` for every group (the first one is for rundll32 itself and says `NOT FOUND`), then the values written, then `Self-test result: 21 value(s) changed` and two hook sites, `terrain texture cache setup` and `texture streaming budget`.

## Install

Copy `out\d3d12.dll` into `...\Anno 1800\Bin\Win64\`, then start the game. `out\d3d12_Anno1800DLLFlickerFix.ini` is only needed to override the texture budget. For the DX12 parts, `Documents\Anno 1800\config\engine.ini` must say `"DeviceType": "DX12"`.

The DLL writes no log in the game. To check that the patch sites match your build, run the self-test above.

## Uninstall

Delete `d3d12.dll` and `d3d12_Anno1800DLLFlickerFix.ini` from `Bin\Win64`.

## Repository layout

| Path | Contents |
|---|---|
| `src\` | `dllmain.cpp` (the fix), `stubs.asm` and `exports.def` (forwarding to the real `d3d12.dll`) |
| `build.bat` | Builds `out\d3d12.dll` |
| `d3d12_Anno1800DLLFlickerFix.ini` | Optional settings file (texture budget override); copied to `out\` by the build |
| `out\` | The current build. Only the DLL and the ini are tracked |
| `tools\exe_analysis\` | Scripts the patch sites were found with; see `tools\README.md` for how to update the fix after a game patch |

## Caveats

- The fix changes a few constants and one instruction in the game's code **in memory** while it runs. Denuvo could object to that. If the game crashes at startup with the DLL present, delete it.
- Only the build listed above is patched. After a game update the DLL does nothing until the sites are updated.
- Another tool that also ships a `d3d12.dll` in `Bin\Win64` would conflict. ReShade usually uses `dxgi.dll`, which is fine.
- The real DLL's data export `D3D12DeviceRemovedExtendedData` (ordinal 108) is replaced by a placeholder. The game doesn't use it.
- Extra memory, all of it only as far as the caches actually fill: up to about 900 MB of video memory for terrain meshes (in practice bounded by the 2,000-node limit), up to 1 GB for streamed terrain pages, up to 1.6 GB for terrain node textures and up to a third of the graphics card's memory for streamed textures; in DX12 about 1.2 GB of system memory for the upload rings and about 16 MB per render context for CPU descriptors.
