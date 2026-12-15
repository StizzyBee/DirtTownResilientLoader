# Dirt Town Resilient Mod Loader

A drop-in compatible, update-resilient Windows x64 mod loader for **Dirt Town**, built to survive most game updates automatically without waiting for manual address-table patches.

## Key Features
- **Dynamic Runtime Hook Resolution:** Scans `dirttown.exe` at startup using PE `.pdata` boundaries, immutable `.rdata` string cross-references, and instruction decoding instead of hardcoding per-build memory offsets.
- **Compatible With Existing Dirt Town & Steam Workshop Mods:** Implements the `ModLoaderApi` (v1-v5) C ABI (`sdk/modloader.h`), Luau bridge, `mods/` folder & `.zip` discovery, Steam Workshop (`steamapps\workshop\content\5275590`) loader-mod discovery across Steam libraries (while leaving native Workshop items to the game), `mod_configs/*.ini`, data overrides, and F10 spawner support.
- **Smart Version-Pin Handling:** `allow unpinned mods = true` (enabled by default in `mod_configs/mod_loader.ini`) lets compatible event/data/Luau mods keep running on new Dirt Town patches instead of disabling them over an outdated manifest build ID.
- **Graceful Per-Feature Degradation:** If a major game rewrite breaks one subsystem, only that feature turns off while healthy hooks and mods keep running.
- **Optional Safe Auto-Updater & Crash Rollback:** `version.dll` stays thin and static while `DirtTownLoader/CoreLoader.dll` and `hooks.json` can auto-update from a configured GitHub Releases repo (with SHA-256 checksum verification and automatic `.bak` rollback if a new core fails startup).

## Installation
1. Download the archive and extract **both** `version.dll` and the `DirtTownLoader\` folder directly into your Dirt Town game folder (next to `dirttown.exe`, e.g. `D:\Steam\steamapps\common\Dirt Town`).
2. Launch Dirt Town normally through Steam.
3. Check `mods\modloader.log` to verify dynamic hook resolution and loaded mods.

## Uninstallation
Delete `version.dll` and the `DirtTownLoader\` folder from your Dirt Town directory. No core game files are modified.

## Configuration & Network Transparency
- **`mod_configs\mod_loader.ini`**: Standard loader options (`spawner`, `extended luau`, `modder mode`, `allow unpinned mods`, `workshop mods`, etc.).
- **`DirtTownLoader\loader_config.ini`**:
  - `auto_update = true` (set `false` to disable all network checks).
  - `update_repo = owner/repo` (blank by default; when set, checks `https://api.github.com/repos/<owner>/<repo>/releases/latest` with a 1.5s timeout and requires a matching `sha256sums.txt`).
  - `offline_mode = false` (set `true` to skip network checks entirely).

## Credits & License
- MIT License. Compatible with the open-source `sdk/modloader.h` C ABI and runtime design pioneered by `veilednet/DirtTownModLoader` and Dear ImGui 1.92.9.
