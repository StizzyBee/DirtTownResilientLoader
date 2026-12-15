# Dirt Town Resilient Mod Loader

![Header](nexus_header.jpg)

A drop-in, update-resilient Windows x64 mod loader for **Dirt Town** (`dirttown.exe`), designed to survive game updates automatically via dynamic PE hook resolution and optional SHA-256 verified auto-updates.

## Features
- **Dynamic Runtime Hook Resolution:** Uses `.rdata` string anchors, PE `.pdata` function entries, call-graph checks, and instruction decoding instead of hardcoded per-build address tables.
- **Per-Build Cache:** Caches resolved offsets in `mods\.data\resolver_cache.ini` and supports optional `DirtTownLoader\hooks.json` overrides.
- **Graceful Per-Feature Degradation:** Installs each hook group (`tick`, `frame`, `draw_item`, `cab_screen`, `camera`, `footer`, `spawner`) independently.
- **Full Compatibility With Existing Mods & Steam Workshop:** Implements `ModLoaderApi` (v1-v5), Luau bridge, `mods\` / `.zip` discovery, Steam Workshop (`steamapps\workshop\content\5275590`) loader-mod discovery (across Steam libraries, while leaving native format-2 Workshop items to Dirt Town), `mod_configs\*.ini`, data overrides, and Dear ImGui `1.92.9`. Includes `allow unpinned mods = true` and `workshop mods = true` in `mod_configs\mod_loader.ini`.
- **Two-Stage Auto-Updater & Crash Rollback:** Static `version.dll` proxy + `DirtTownLoader\CoreLoader.dll` with WinHTTP GitHub Releases checks, `sha256sums.txt` verification, opt-out config (`auto_update = false` / `offline_mode = true`), and `.bak` crash rollback.

## Installation
1. Download `DirtTownResilientLoader-v4.2.0-nexus.zip` from [Releases](../../releases).
2. Extract `version.dll` and the `DirtTownLoader\` folder next to `dirttown.exe`.
3. Launch Dirt Town via Steam and check `mods\modloader.log`.

## Building from Source
Requires Visual Studio 2022 (MSVC x64 C++20 + MASM) and CMake 3.25+:

```bat
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build
python tools/package_nexus.py
```

### Offline Patch Verification
```bat
build\test_cpp_resolver.exe "D:\Steam\steamapps\common\Dirt Town\dirttown.exe"
python tools/verify_exe.py "D:\Steam\steamapps\common\Dirt Town\dirttown.exe"
```

## License & Credits
MIT License. Built with Dear ImGui `1.92.9-docking` and compatible with the `sdk/modloader.h` (`ModLoaderApi`) design from [veilednet/DirtTownModLoader](https://github.com/veilednet/DirtTownModLoader).
