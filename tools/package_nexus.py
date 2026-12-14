"""
Packages DirtTownResilientLoader into a clean Nexus Mods ZIP archive and
generates sha256sums.txt for GitHub Releases auto-updating.
"""
import argparse
import hashlib
import os
import shutil
import zipfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))


def sha256_file(path: str) -> str:
    h = hashlib.sha256()
    with open(path, "rb") as f:
        while True:
            chunk = f.read(65536)
            if not chunk:
                break
            h.update(chunk)
    return h.hexdigest()


def main():
    ap = argparse.ArgumentParser(description="Package DirtTownResilientLoader for Nexus Mods and GitHub Releases")
    ap.add_argument("--build-dir", default=os.path.join(ROOT, "build"))
    ap.add_argument("--version", default="4.1.0")
    ap.add_argument("--out-dir", default=os.path.join(ROOT, "dist"))
    args = ap.parse_args()

    version_dll = os.path.join(args.build_dir, "version.dll")
    core_dll = os.path.join(args.build_dir, "CoreLoader.dll")
    for p in (version_dll, core_dll):
        if not os.path.isfile(p):
            raise FileNotFoundError(f"Missing build artifact: {p}")

    stage = os.path.join(args.out_dir, "staging")
    if os.path.exists(stage):
        shutil.rmtree(stage)
    loader_sub = os.path.join(stage, "DirtTownLoader")
    os.makedirs(loader_sub, exist_ok=True)

    shutil.copy2(version_dll, os.path.join(stage, "version.dll"))
    shutil.copy2(core_dll, os.path.join(loader_sub, "CoreLoader.dll"))
    shutil.copy2(os.path.join(ROOT, "LICENSE"), os.path.join(stage, "LICENSE"))
    shutil.copy2(os.path.join(ROOT, "NEXUS_README.md"), os.path.join(stage, "README.txt"))

    hooks_json = os.path.join(loader_sub, "hooks.json")
    with open(hooks_json, "w", encoding="utf-8") as f:
        f.write("{\n}\n")

    cfg_ini = os.path.join(loader_sub, "loader_config.ini")
    with open(cfg_ini, "w", encoding="utf-8") as f:
        f.write(
            "# Dirt Town Resilient Mod Loader configuration\n"
            "# Set auto_update = false to disable all network update checks.\n"
            "auto_update = true\n\n"
            "# Optional GitHub repository (owner/repo) for CoreLoader.dll and hooks.json updates.\n"
            "update_repo = StizzyBee/DirtTownResilientLoader\n\n"
            "# Set offline_mode = true to skip all network checks.\n"
            "offline_mode = false\n\n"
            "# Fast connection timeout in milliseconds so offline startup never hangs.\n"
            "connect_timeout_ms = 1500\n"
        )

    zip_name = f"DirtTownResilientLoader-v{args.version}-nexus.zip"
    zip_path = os.path.join(args.out_dir, zip_name)
    with zipfile.ZipFile(zip_path, "w", compression=zipfile.ZIP_DEFLATED, compresslevel=9) as zf:
        for base, _, files in os.walk(stage):
            for fn in sorted(files):
                full = os.path.join(base, fn)
                rel = os.path.relpath(full, stage).replace("\\", "/")
                zf.write(full, rel)

    sums_path = os.path.join(args.out_dir, "sha256sums.txt")
    with open(sums_path, "w", encoding="utf-8") as f:
        for label, p in [
            ("version.dll", os.path.join(stage, "version.dll")),
            ("CoreLoader.dll", os.path.join(loader_sub, "CoreLoader.dll")),
            ("hooks.json", hooks_json),
            (zip_name, zip_path),
        ]:
            f.write(f"{sha256_file(p)}  {label}\n")

    # Also copy standalone CoreLoader.dll and hooks.json to dist/ for GitHub Releases upload
    shutil.copy2(os.path.join(loader_sub, "CoreLoader.dll"), os.path.join(args.out_dir, "CoreLoader.dll"))
    shutil.copy2(hooks_json, os.path.join(args.out_dir, "hooks.json"))

    print("Packaged Nexus archive:", zip_path)
    print("Generated checksums:", sums_path)


if __name__ == "__main__":
    main()
