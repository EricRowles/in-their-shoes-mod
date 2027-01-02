"""
Build and Deploy Script for InTheirShoes
Builds the C++ SKSE plugin (MSVC x64 Release) and compiles all Papyrus scripts (.psc -> .pex),
then deploys the artifacts to the mod folders listed in .env. --no-deploy skips the deploy step, and
--cpp-only builds only the plugin.

Machine-specific paths are read from .env in the repo root (not committed). Copy .env.example to .env
and fill it in.
"""

import argparse
import os
import subprocess
import shutil
import sys

# Paths
REPO_ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), ".."))
ENV_FILE = os.path.join(REPO_ROOT, ".env")
ENV_KEYS = ("VCVARS_BAT", "SKYRIM_DIR", "PAPYRUS_IMPORTS", "DEPLOY_TARGETS")
CMAKE_BUILD_DIR = os.path.join(REPO_ROOT, "SKSEPlugin", "build", "release-msvc")

SCRIPTS_SRC = os.path.join(REPO_ROOT, "source", "scripts")
SCRIPTS_PEX_OUT = os.path.join(REPO_ROOT, "scripts")
# The plugin and its add-ons (package_mod.py puts each add-on in its own zip)
PLUGIN_DLL = "InTheirShoes.dll"
ADDON_DLLS = ("InTheirShoes_ErinRace.dll", "InTheirShoes_Daegon.dll")
DLL_NAMES = (PLUGIN_DLL, *ADDON_DLLS)
DLL_REPO_DIR = os.path.join(REPO_ROOT, "SKSE", "Plugins")


def load_env():
    """Reads KEY=VALUE lines from .env. Values set in the environment take precedence."""
    values = {}
    if os.path.exists(ENV_FILE):
        with open(ENV_FILE, encoding="utf-8") as f:
            for line in f:
                line = line.strip()
                if not line or line.startswith("#") or "=" not in line:
                    continue
                key, value = line.split("=", 1)
                values[key.strip()] = value.strip().strip('"')
    for key in ENV_KEYS:
        if os.environ.get(key):
            values[key] = os.environ[key]
    return values


def require(env, key):
    value = env.get(key, "")
    if not value:
        print(f"Error: {key} is not set. Copy .env.example to .env in the repo root and fill it in.")
        sys.exit(1)
    return value


def path_list(value):
    return [p.strip() for p in value.split(";") if p.strip()]


ENV = load_env()


def build_cpp():
    print("\n=== [1/3] Building C++ Plugins ===")
    vcvars_bat = require(ENV, "VCVARS_BAT")
    if not os.path.exists(CMAKE_BUILD_DIR):
        print(f"Error: Build directory not found: {CMAKE_BUILD_DIR}")
        sys.exit(1)

    path = os.environ.get("PATH", "")
    new_path = os.pathsep.join([p for p in path.split(os.pathsep) if "mingw" not in p.lower() and "winlibs" not in p.lower()])
    env = os.environ.copy()
    env["PATH"] = new_path

    cmd = f'call "{vcvars_bat}" && cmake --build "{CMAKE_BUILD_DIR}" --config Release'
    res = subprocess.run(cmd, shell=True, capture_output=True, text=True, env=env)
    if res.returncode != 0:
        print("C++ Build Failed!")
        print(res.stdout)
        print(res.stderr)
        sys.exit(res.returncode)
    print("C++ Plugin build successful!")
    # Only rebuilt files report warnings, so a warning shows on the build that introduced it
    warnings = sorted({line.strip() for line in res.stdout.splitlines() if ": warning C" in line})
    for line in warnings:
        print(line)
    if warnings:
        print(f"{len(warnings)} compiler warning(s)")

    os.makedirs(DLL_REPO_DIR, exist_ok=True)
    for name in DLL_NAMES:
        shutil.copy2(os.path.join(CMAKE_BUILD_DIR, name), os.path.join(DLL_REPO_DIR, name))
    print(f"Copied {', '.join(DLL_NAMES)} to: {os.path.relpath(DLL_REPO_DIR, REPO_ROOT)}")


def compile_papyrus():
    print("\n=== [2/3] Compiling Papyrus Scripts (.psc -> .pex) ===")
    skyrim_dir = require(ENV, "SKYRIM_DIR")
    compiler_exe = os.path.join(skyrim_dir, "Papyrus Compiler", "PapyrusCompiler.exe")
    flags_file = os.path.join(skyrim_dir, "Data", "Source", "Scripts", "TESV_Papyrus_Flags.flg")
    imports = [SCRIPTS_SRC] + path_list(require(ENV, "PAPYRUS_IMPORTS"))

    os.makedirs(SCRIPTS_PEX_OUT, exist_ok=True)
    import_arg = ";".join(imports)

    psc_files = [f for f in os.listdir(SCRIPTS_SRC) if f.endswith(".psc")]
    failed = []
    for f in psc_files:
        psc_path = os.path.join(SCRIPTS_SRC, f)
        cmd = [
            compiler_exe,
            psc_path,
            f"-f={flags_file}",
            f"-i={import_arg}",
            f"-o={SCRIPTS_PEX_OUT}"
        ]
        res = subprocess.run(cmd, capture_output=True, text=True)
        if res.returncode != 0:
            print(f"[FAIL] {f}")
            print(res.stdout)
            print(res.stderr)
            failed.append(f)
        else:
            print(f"[OK]   {f}")

    if failed:
        print(f"\nPapyrus compilation failed for: {', '.join(failed)}")
        sys.exit(1)
    print("All Papyrus scripts compiled successfully!")


def remove_stale_scripts(folder, extension, script_names):
    """Removes the mod's scripts (ITS_*) in a deploy folder that the repo no longer has."""
    keep = {name.lower() for name in script_names}
    for f in os.listdir(folder):
        name, ext = os.path.splitext(f)
        if ext.lower() == extension and name.lower().startswith("its_") and name.lower() not in keep:
            os.remove(os.path.join(folder, f))
            print(f"Removed stale script: {os.path.join(folder, f)}")


def deploy():
    print("\n=== [3/3] Deploying to Mod Folders ===")
    targets = path_list(ENV.get("DEPLOY_TARGETS", ""))
    if not targets:
        print("DEPLOY_TARGETS is empty in .env; skipping deployment.")
        return

    dll_locked = []
    for target in targets:
        os.makedirs(target, exist_ok=True)

        dll_dir = os.path.join(target, "SKSE", "Plugins")
        os.makedirs(dll_dir, exist_ok=True)

        for name in DLL_NAMES:
            try:
                shutil.copy2(os.path.join(DLL_REPO_DIR, name), os.path.join(dll_dir, name))
                print(f"Deployed {name} -> {dll_dir}")
            except PermissionError:
                # The game is running from this folder
                print(f"{name} locked by another process (NOT deployed): {dll_dir}")
                dll_locked.append(os.path.join(target, name))

        # The scripts the repo has now; the mod's scripts deleted from the repo are removed from the target
        script_names = sorted(os.path.splitext(f)[0] for f in os.listdir(SCRIPTS_SRC) if f.endswith(".psc"))

        pex_dir = os.path.join(target, "scripts")
        os.makedirs(pex_dir, exist_ok=True)
        for name in script_names:
            shutil.copy2(os.path.join(SCRIPTS_PEX_OUT, name + ".pex"), os.path.join(pex_dir, name + ".pex"))
        remove_stale_scripts(pex_dir, ".pex", script_names)
        print(f"Deployed PEX scripts -> {pex_dir}")

        src_dir = os.path.join(target, "source", "scripts")
        os.makedirs(src_dir, exist_ok=True)
        for name in script_names:
            shutil.copy2(os.path.join(SCRIPTS_SRC, name + ".psc"), os.path.join(src_dir, name + ".psc"))
        remove_stale_scripts(src_dir, ".psc", script_names)
        print(f"Deployed PSC sources -> {src_dir}")

        esp_src = os.path.join(REPO_ROOT, "InTheirShoes.esp")
        if os.path.exists(esp_src):
            try:
                shutil.copy2(esp_src, os.path.join(target, "InTheirShoes.esp"))
                print(f"Deployed ESP -> {target}")
            except PermissionError:
                print(f"ESP locked by another process (skipping copy): {target}")

    if dll_locked:
        print(f"\nDeployment incomplete: these weren't replaced: {', '.join(dll_locked)}. Close the game and run again.")
        sys.exit(1)
    print("\nDeployment complete!")


def main():
    parser = argparse.ArgumentParser(description="Build the plugin, compile Papyrus and deploy to DEPLOY_TARGETS.")
    parser.add_argument("--no-deploy", action="store_true", help="build and compile, but don't copy to the mod folders")
    parser.add_argument("--cpp-only", action="store_true", help="only build the C++ plugin (implies --no-deploy)")
    args = parser.parse_args()

    build_cpp()
    if args.cpp_only:
        return
    compile_papyrus()
    if not args.no_deploy:
        deploy()


if __name__ == "__main__":
    main()
