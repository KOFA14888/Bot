"""Builds native/build/libstandoff.so (arm64-v8a, Android 26+) with the NDK r21e clang, no CMake needed.
Usage:  python build.py            (from anywhere)
"""
import concurrent.futures
import os
import pathlib
import shutil
import subprocess
import sys

ROOT = pathlib.Path(__file__).resolve().parent
BOT = ROOT.parent
NDK = pathlib.Path(os.environ.get("NDK", r"E:\Android\Sdk\ndk\21.4.7075529"))
TC = NDK / "toolchains" / "llvm" / "prebuilt" / "windows-x86_64" / "bin"
CC = str(TC / "clang.exe")
CXX = str(TC / "clang++.exe")
STRIP = str(TC / "llvm-strip.exe")
TARGET = "--target=aarch64-linux-android26"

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
    if f.suffix == ".cpp":
        cmd = [CXX, TARGET] + CXXF + INC + ["-c", str(f), "-o", str(o)]
    elif f.suffix == ".S":
        cmd = [CC, TARGET] + CF + INC + ["-c", str(f), "-o", str(o)]
    else:
        cmd = [CC, TARGET] + CF + INC + ["-c", str(f), "-o", str(o)]
    r = subprocess.run(cmd, capture_output=True, text=True)
    return f, o, r.returncode, (r.stdout or "") + (r.stderr or "")


def main():
    if not pathlib.Path(CXX).exists():
        print("NDK clang++ not found:", CXX)
        return 2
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
        "-Wl,--gc-sections", "-Wl,--build-id=none", "-Wl,-z,max-page-size=16384", "-Wl,-z,common-page-size=16384",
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

