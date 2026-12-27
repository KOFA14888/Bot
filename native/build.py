"""Builds native/build/libstandoff.so (arm64-v8a, Android 26+) and copies it to dist/.

Usage:  python build.py [--tag NAME | --random-tag] [--silent] [--ndk PATH]

The NDK is taken from --ndk, $NDK, $ANDROID_NDK_HOME or $ANDROID_NDK_ROOT (first hit wins), and the host toolchain
directory (windows-x86_64 / linux-x86_64 / darwin-x86_64) plus the .exe suffix are detected, so the same script builds
on a PC and in GitHub Actions.

  --tag NAME     logcat tag baked into the binary (default "imservice");
  --random-tag   fresh random tag per build (printed);
  --silent       compile logging out entirely (-DMOD_SILENT) - no logcat output at all;
  --ndk PATH     NDK root for this run.
"""
import concurrent.futures
import os
import pathlib
import secrets
import shutil
import subprocess
import sys

ROOT = pathlib.Path(__file__).resolve().parent
BOT = ROOT.parent

TARGET = "--target=aarch64-linux-android26"
LOG_TAG = "imservice"
SILENT = False


def host_tag() -> str:
    if sys.platform.startswith("win"):
        return "windows-x86_64"
    if sys.platform == "darwin":
        return "darwin-x86_64"
    return "linux-x86_64"


def ndk_root(argv: list) -> pathlib.Path:
    if "--ndk" in argv:
        return pathlib.Path(argv[argv.index("--ndk") + 1])
    for a in argv:
        if a.startswith("--ndk="):
            return pathlib.Path(a.split("=", 1)[1])
    for key in ("NDK", "ANDROID_NDK_HOME", "ANDROID_NDK_ROOT", "ANDROID_NDK"):
        val = os.environ.get(key)
        if val:
            return pathlib.Path(val)
    for guess in (r"E:\Android\Sdk\ndk\21.4.7075529", "~/Android/Sdk/ndk-bundle"):
        p = pathlib.Path(os.path.expanduser(guess))
        if p.exists():
            return p
    return pathlib.Path("")


NDK = ndk_root(sys.argv[1:])
TC = NDK / "toolchains" / "llvm" / "prebuilt" / host_tag() / "bin"
EXE = ".exe" if sys.platform.startswith("win") else ""
CC = str(TC / ("clang" + EXE))
CXX = str(TC / ("clang++" + EXE))
STRIP = str(TC / ("llvm-strip" + EXE))

BUILD = ROOT / "build"
OBJ = BUILD / "obj"
DIST = BOT / "dist"

SH = ROOT / "vendor" / "shadowhook" / "cpp"
INC = [
    f"-I{ROOT / 'src'}",
    f"-I{ROOT / 'vendor' / 'imgui'}",
    f"-I{ROOT / 'vendor' / 'imgui' / 'backends'}",
    f"-I{SH / 'include'}",
    f"-I{SH}",
    f"-I{SH / 'arch' / 'arm64'}",
    f"-I{SH / 'common'}",
    f"-I{SH / 'third_party' / 'xdl'}",
    f"-I{SH / 'third_party' / 'bsd'}",
    f"-I{SH / 'third_party' / 'lss'}",
]
CXXF = [
    "-std=c++2a", "-O2", "-fPIC", "-fvisibility=hidden", "-ffunction-sections", "-fdata-sections",
    "-DIMGUI_IMPL_OPENGL_ES3", "-DIMGUI_DISABLE_DEMO_WINDOWS", "-DIMGUI_DISABLE_DEBUG_TOOLS",
    "-Wall", "-Wextra", "-Wno-unused-parameter",
]


def defines() -> list:
    out = [f'-DMOD_TAG="{LOG_TAG}"']
    if SILENT:
        out.append("-DMOD_SILENT")
    return out
CF = ["-O2", "-fPIC", "-fvisibility=hidden", "-ffunction-sections", "-fdata-sections",
      "-Wno-unused-parameter", "-Wno-unused-function", "-Wno-pointer-sign", "-Wno-macro-redefined",
      "-Wno-ignored-attributes", "-Wno-deprecated-declarations", "-Wno-unknown-warning-option"]


def sources():
    out = []
    for f in sorted((ROOT / "src").glob("*.cpp")):
        out.append(f)
    for name in ("imgui.cpp", "imgui_draw.cpp", "imgui_tables.cpp", "imgui_widgets.cpp"):
        out.append(ROOT / "vendor" / "imgui" / name)
    out.append(ROOT / "vendor" / "imgui" / "backends" / "imgui_impl_opengl3.cpp")
    sh = []
    for pat in ("*.c", "arch/arm64/*.c", "arch/arm64/*.S", "common/*.c", "third_party/*/*.c"):
        sh += sorted(SH.glob(pat))
    for f in sh:
        if f.name == "sh_jni.c":
            continue
        out.append(f)
    # avoid duplicates (glob '*.c' only hits top level, fine)
    seen = set()
    uniq = []
    for f in out:
        key = str(f)
        if key in seen:
            continue
        seen.add(key)
        uniq.append(f)
    return uniq


def obj_path(f: pathlib.Path) -> pathlib.Path:
    rel = f.relative_to(ROOT)
    return OBJ / (str(rel).replace("\\", "_").replace("/", "_") + ".o")


def compile_one(f: pathlib.Path):
    o = obj_path(f)
    o.parent.mkdir(parents=True, exist_ok=True)
    defs = defines()
    if f.suffix == ".cpp":
        cmd = [CXX, TARGET] + CXXF + defs + INC + ["-c", str(f), "-o", str(o)]
    elif f.suffix == ".S":
        cmd = [CC, TARGET] + CF + INC + ["-c", str(f), "-o", str(o)]
    else:
        cmd = [CC, TARGET] + CF + INC + ["-c", str(f), "-o", str(o)]
    r = subprocess.run(cmd, capture_output=True, text=True)
    return f, o, r.returncode, (r.stdout or "") + (r.stderr or "")


def main():
    global LOG_TAG, SILENT
    argv = sys.argv[1:]
    if "--silent" in argv:
        SILENT = True
    if "--tag" in argv:
        LOG_TAG = argv[argv.index("--tag") + 1]
    elif "--random-tag" in argv:
        import secrets

        LOG_TAG = "s" + secrets.token_hex(3)
    if not pathlib.Path(CXX).exists():
        print("NDK clang++ not found:", CXX)
        print("  set NDK / ANDROID_NDK_HOME or pass --ndk <path>")
        return 2
    print(f"toolchain: {CXX}")
    print(f"log tag: {LOG_TAG}{' (silent build)' if SILENT else ''}")
    BUILD.mkdir(parents=True, exist_ok=True)
    OBJ.mkdir(parents=True, exist_ok=True)
    files = sources()
    print(f"compiling {len(files)} files with {CXX}")
    objs = []
    failed = False
    with concurrent.futures.ThreadPoolExecutor(max_workers=min(2, os.cpu_count() or 2)) as ex:
        futs = [ex.submit(compile_one, f) for f in files]
        for fut in concurrent.futures.as_completed(futs):
            f, o, rc, msg = fut.result()
            if rc != 0:
                failed = True
                print(f"\n=== FAILED: {f.relative_to(ROOT)}\n{msg}")
            elif msg.strip():
                # show warnings compactly
                for line in msg.splitlines():
                    if "warning:" in line or "error:" in line:
                        print(f"[{f.name}] {line}")
            objs.append(o)
    if failed:
        print("build FAILED")
        return 1
    objs = [obj_path(f) for f in files]
    exports = BUILD / "exports.map"
    exports.write_text("{\n  global:\n    shadowhook_interceptor_glue;\n  local:\n    *;\n};\n")
    out_so = BUILD / "libstandoff.so"
    link = [
        CXX, TARGET, "-shared", "-o", str(out_so)] + [str(o) for o in objs] + [
        "-static-libstdc++", "-Wl,--exclude-libs,ALL", f"-Wl,--version-script={exports}",
        "-Wl,--gc-sections",
        # keep the build-id note: it gives the file a PT_NOTE program header, which patch_main.py repurposes into the
        # PT_LOAD that carries the dlopen stub. With --build-id=none there is no PT_NOTE and the loader cannot be
        # installed without rewriting the program header table.
        "-Wl,-z,max-page-size=16384", "-Wl,-z,common-page-size=16384",
        "-llog", "-lEGL", "-lGLESv3", "-ldl",
    ]
    print("linking...")
    r = subprocess.run(link, capture_output=True, text=True)
    if r.returncode != 0:
        print("LINK FAILED\n" + r.stdout + r.stderr)
        return 1
    stripped = BUILD / "libstandoff.stripped.so"
    r = subprocess.run([STRIP, "--strip-unneeded", "-o", str(stripped), str(out_so)], capture_output=True, text=True)
    if r.returncode != 0:
        print("strip failed:", r.stderr)
        final = out_so
    else:
        final = stripped
    DIST.mkdir(parents=True, exist_ok=True)
    shutil.copyfile(final, DIST / "libstandoff.so")
    print(f"OK: {final} ({final.stat().st_size} bytes) -> {DIST / 'libstandoff.so'}")
    return 0


if __name__ == "__main__":
    sys.exit(main())

