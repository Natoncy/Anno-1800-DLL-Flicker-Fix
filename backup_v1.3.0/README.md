# AnnoDescriptorFix

Fixes two fixed-size limits in Anno 1800's DirectX 12 renderer: the late-game shadow flicker, and descriptor-pool overflows that corrupt rendering or crash the game. `Anno1800.exe` is never modified on disk.

## Bug 1: shadow flicker (shadow culling capacity)

The shadow pass culls shadow casters on the GPU (`shaders/fx/model_culler.fx`, `prop_culler.fx`). Every frame, the CPU collects all shadow-casting models into a list (`0x141ED7670`). The dispatch (`0x141ED6E90`) then checks the list against the GPU buffer's capacity:

```
if (objects > inputBuffer.capacity || batches > drawArgsBuffer.capacity)
    return false;   // caller 0x141ED5290 then skips drawing all GPU-culled model shadows this frame
```

The buffers are created once in `0x141D94D10`. The only caller always picks the "small" sizes: **26,624 objects and 6,144 draw batches**. A 106,496 / 24,576 variant exists but is never used. In a big late-game city, more shadow casters than that are in view. Near the limit, model shadows disappear on some frames and come back on others, and nothing is logged. The prop culler (trees, fields, decorations) has the same skip. Its capacity comes from a settings formula, with a "double" flag the game never sets.

The DLL raises the model culler to 262,144 objects and 65,536 batches, and turns on the prop culler's doubled capacity. Everything downstream is sized from these values: the output buffer is objects × 4 cascades, and the dispatch check reads the buffer size.

Since 1.2 the prop capacity can be raised further (×3, ×5 or ×9) by changing the scale byte of the doubling instruction (`lea r15d,[rcx+rcx]` → `[rcx+rcx*4]`). With `Diagnostics=1`, the model and prop dispatch functions are wrapped. Every 10 seconds the log shows the peak object and batch counts against capacity, and how many passes were skipped:

```
Model shadows: peak 41000 / 262144 objects (15%), 2100 / 65536 batches, 0 of 600 passes over capacity (skipped), 0 total
```

## Ground-texture flicker (terrain texture cache)

Terrain materials are baked into a fixed-size texture-array cache (`0x141EBA720`). Its slice count is `budget (settings+0x164) × factor (settings+0xB0) / bytes per slice`, and there is no clamp. When more terrain tiles are in view than the cache holds, tiles keep evicting each other. `TerrainCacheScale` multiplies the factor, but only while the game computes that size. The result is capped so it stays below D3D12's 2048-slice limit. The log shows the resulting slice count.

## Bug 2: descriptor pool overflow

When the DX12 renderer starts, Anno 1800 creates fixed-size descriptor pools (a descriptor is the handle a shader uses to find a texture or buffer):

| Pool | Size | Set at (RVA) |
|---|---:|---|
| CPU CBV/SRV/UAV pool, per render context | 65,536 | `0x1D6A014` |
| Shader-visible heap | 999,968 | `0x1D543EE` |
| └ permanent part | 499,968 | `0x1D5449A` |
| └ per-frame (transient) part, 6 slices | 500,000 | `0x1D6A1AC`–`0x1D6A1D8` |

When a pool is full the game logs `Increase the size of the ... descriptor pool` and keeps allocating anyway:

- **CPU pool:** wraps around to slot 0 and overwrites descriptors that live objects still use (`rd3d::CCPUDescriptorPool12::AllocateCPUDescriptor`).
- **Permanent pool:** runs past its end into the per-frame region, which is rewritten every frame (`rd3d::CPermanentGPUDescriptorPool12::AllocateGPUDescriptors`).

Objects then render with wrong or constantly overwritten textures and buffers. That's the flicker, and it can end in "Present failed" (a GPU crash). DX11 doesn't use these pools. Big cities and many islands or sessions mean more descriptors.

## What the DLL does

`d3d12.dll` sits next to `Anno1800.exe`. The game delay-loads `d3d12.dll` by name and it isn't a protected system DLL, so Windows picks this one. It forwards every export to the real `C:\Windows\System32\d3d12.dll`.

When the game creates its D3D12 device, and before the renderer builds its pools, the DLL:

1. Checks the bytes at every patch site. If anything differs (a different game build), it changes nothing.
2. Raises the CPU pool size (default 524,288).
3. Tests how large a shader-visible heap the GPU accepts. It then grows the heap and the permanent pool by the same amount (default +500,000, halved until the GPU accepts it). The per-frame slices are positioned from the permanent size, so they move up automatically.
4. If the GPU can't take a larger heap, it moves 100,000 descriptors from the first per-frame slice (300,000) to the permanent pool instead.

Supported: Anno 1800 build 2024-11-11 (v18.4.1412158), DX12 mode.

## Build

Needs Visual Studio with the C++ x64 tools. Run `build.bat`. The output is `out\d3d12.dll` and `out\AnnoDescriptorFix.ini`.

## Self-test (optional, doesn't start the game)

```
rundll32.exe out\d3d12.dll,SelfTest "F:\SteamLibrary\steamapps\common\Anno 1800\Bin\Win64\Anno1800.exe"
```

This maps the exe read-only (it doesn't run it), checks and patches that private copy, and creates a real D3D12 device through the proxy. The results go to `out\AnnoDescriptorFix.log`. Expected lines:

- `Patch sites: CPU pool found, GPU heap/permanent pool found, transient slices found`
- the values written (`...: 65536 -> 524288` etc.)
- which heap size the GPU accepted

## Install

Copy `out\d3d12.dll` and `out\AnnoDescriptorFix.ini` into `...\Anno 1800\Bin\Win64\`, then start the game in DX12 mode.

Check `Bin\Win64\AnnoDescriptorFix.log`. It should list `model shadow cull objects: 26624 -> 262144`, then `Done: N value(s) changed in memory.`, then `shadow culling buffers not created yet (new capacity applies)`. The game's own log (`Documents\Anno 1800\log\`) should no longer show `Increase the size of the ... descriptor pool`.

## Uninstall

Delete `d3d12.dll`, `AnnoDescriptorFix.ini` and `AnnoDescriptorFix.log` from `Bin\Win64`.

## Settings (`AnnoDescriptorFix.ini`)

| Key | Default | Meaning |
|---|---:|---|
| `Enabled` | 1 | 0 = pass-through only |
| `ModelShadowCullObjects` | 262144 | Shadow-casting model instances per frame (game: 26624) |
| `ModelShadowCullBatches` | 65536 | Shadow draw batches per frame (game: 6144) |
| `PropShadowCullMultiplier` | 5 | Prop shadow culler capacity: 1 (game), 2 (built-in doubling), 3, 5, 9 |
| `TerrainCacheScale` | 2.0 | Baked terrain texture cache multiplier (ground textures), capped below 2048 slices |
| `Diagnostics` | 1 | Log shadow-culling load every 10 s and the terrain cache size |
| `ShadowCascadeCulling` | 0 | Game default 1. 0 turns off the shader's per-cascade culling test (`cModelCullingEnabled` / `cPropCullingEnabled`, bytes at model renderer +0x8A8 / prop renderer +0xA8), so every shadow caster goes into every cascade |

The log is appended across game starts (reset above 4 MB), with a date line per start.
| `CpuPoolSize` | 524288 | CPU pool per render context (game: 65536; 6 contexts) |
| `PermanentPoolExtra` | 500000 | Extra permanent GPU descriptors via a larger heap (halved until the GPU accepts it) |
| `MinPermanentPoolExtra` | 100000 | Below this, use the fallback |
| `TransientToPermanent` | 100000 | Fallback: moved from per-frame slice 0 to the permanent pool (max 200000) |
| `Log` | 1 | Write `AnnoDescriptorFix.log` |

## Caveats

- The fix changes a few constants in the game's code **in memory** while it runs. Denuvo could object to that. If the game crashes at startup with the DLL present, delete it.
- Only the build listed above is patched. After a game update the DLL does nothing until the sites are updated.
- Another tool that also ships a `d3d12.dll` in `Bin\Win64` would conflict. ReShade usually uses `dxgi.dll`, which is fine.
- The real DLL's data export `D3D12DeviceRemovedExtendedData` (ordinal 108) is replaced by a placeholder. The game doesn't use it.
- Extra memory use: about 16 MB per render context of CPU descriptors at the default size. The larger shadow culling buffers take about 30 MB of GPU memory.
