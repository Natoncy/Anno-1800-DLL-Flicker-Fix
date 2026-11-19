# Tools

Nothing here is needed to build or use the fix. These are the scripts the patch sites were found with.

## exe_analysis

Read-only helpers for `Anno1800.exe` (Python 3 with numpy, plus `dumpbin.exe` from the Visual Studio C++ tools). The exe is memory-mapped and never written. Paths to the exe and to dumpbin are constants at the top of `pe.py`; the MSVC version in the dumpbin path changes with Visual Studio updates.

All addresses are RVAs in hex (subtract the image base `0x140000000` from what a disassembler shows).

| Command | What it does |
|---|---|
| `python pe.py secs` | Section table. Code is in `.text`, strings in `.xtext`; `.text1` is the Denuvo blob |
| `python pe.py str "Increase the size of"` | Finds strings containing the text and lists the code that references each (RIP-relative), with the enclosing function |
| `python pe.py dis 1eb98c0 1eb9905 [-b]` | Disassembles a range; `-b` shows the bytes, needed for patch signatures |
| `python pe.py fn 1d60500` | Disassembles the whole function containing the address (bounds from the exception directory) |
| `python pe.py xref 62BC5E8` | All RIP-relative references to a global |
| `python pe.py callers 1eb98c0` | Direct `call` / `jmp` sites of a function |
| `python writers.py 62BC758` | Where a global pointer is assigned (finds constructors) |
| `python setrefs.py 62BC5E8 "\+0*168h\]"` | Lines matching a regex near each reference to a global |
| `python setrefs2.py 62BC5E8 "\+0*16[48]h\]"` | Same, but over every whole function that references the global |
| `python findimm.py 164 168` | Stores to `[reg+disp]` for the given displacements |
| `python findconst.py 05A00000` | Where a 32-bit constant occurs in code and data |
| `python strs.py` then `python grepstr.py "regex" ["exclude regex"]` | Dumps all strings once, then searches them |
| `python rng.py 051e8c00 051e9c40 ["regex"]` | Strings in an address range (after `strs.py`) |

Large functions come in several chunks in the exception directory, so `fn` can stop early; continue with `dis` from where it ended.

### Updating the fix for a new game build

Every patch site in `src/dllmain.cpp` has a byte signature, so on another build the DLL simply does nothing. To find the sites again:

1. Start from a string that survives updates: `pe.py str "Increase the size of"` gives the descriptor pools, the upload ring (`dynamic resource pool`) and their allocators.
2. For sites without strings, start from the globals: the render settings object (`TerrainCacheSizeFactor` is read at `+0xB0`), the terrain cache singleton. `writers.py` finds where they are created, `xref` where they are used.
3. Take the bytes with `dis ... -b`, update RVA and signature in the `PatchSite` / `HookSite` tables, rebuild, and run the self-test from the main README.
