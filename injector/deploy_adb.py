"""Root-based deploy of the internal native mod (no APK modification).

Temporary root: every command here goes through `su -c` exactly once per script, so it works with a root that
disappears when the adb shell dies (Magisk "temporary root", KernelSU manager root granted per session, one-shot
exploits). Nothing is installed, no su binary is required to stay. Consequences:
  * the patched libmain.so stays on the device after root is gone, so the mod keeps loading;
  * `restore` needs root again - run it while your temporary root is still alive, or the game stays patched;
  * `probe` prints whether root looks permanent (su -v) or session-scoped, and the exact restore command.

Commands:

What it does (all on the device, through `su`):
  1. backs up the original libmain.so once to /data/local/tmp/standoff_backup/
  2. force-stops Standoff 2
  3. writes dist/libmain.so (patched: DT_INIT -> dlopen("libstandoff.so")) and dist/libstandoff.so
     into the app's native lib directory (/data/app/.../lib/arm64) in place
  4. fixes owner / mode / SELinux label, verifies sha256 against the local files
  5. optionally launches the game and streams the StandoffMod log

Commands:
  python injector/deploy_adb.py deploy  [--no-launch] [--wait 40] [--serial 197bae0]
  python injector/deploy_adb.py restore [--serial 197bae0]
  python injector/deploy_adb.py logs    [-n 200] [--serial 197bae0]
  python injector/deploy_adb.py weigh   [--serial 197bae0]
  python injector/deploy_adb.py probe   [--serial ...]        # root type, build identity, lib paths
  python injector/deploy_adb.py dump    [--serial ...]        # pull libunity.so + libmain.so into work/
  python injector/deploy_adb.py deploy  --temp-root [--force]
  python injector/deploy_adb.py deploy  --lib-name lib1a2b3c4d.so --cleanup-after 25
  python injector/deploy_adb.py cleanup [--serial ...]        # restore on-disk state while the game keeps running

Hardening flags (see native/src/stealth.h for what they do and do not hide):
  --lib-name NAME     payload file name, random by default: the loader stub is patched with it, so no fixed string
                      "libstandoff.so" is left either on disk or in /proc/self/maps;
  --cleanup-after N   after N seconds of the game running, the original libmain.so is renamed back and the payload is
                      deleted. The process already has both mapped, so the mod keeps working while the files are
                      pristine again. The next launch starts without the mod.
"""
import argparse
import hashlib
import os
import re
import struct
import pathlib
import subprocess
import sys

ROOT = pathlib.Path(__file__).resolve().parent.parent
ADB = os.environ.get("ADB", r"E:\Android\Sdk\platform-tools\adb.exe")
PKG = "com.axlebolt.standoff2"
REMOTE_DIR = "/data/local/tmp/standoff_deploy"
BACKUP_DIR = "/data/local/tmp/standoff_backup"
LOCAL_MAIN = ROOT / "dist" / "libmain.so"
LOCAL_MOD = ROOT / "dist" / "libstandoff.so"

DEPLOY_SH = r"""#!/system/bin/sh
PKG=com.axlebolt.standoff2
T=/data/local/tmp/standoff_deploy
BK=/data/local/tmp/standoff_backup
NAME=__PAYLOAD__
APK=$(pm path $PKG | head -n 1 | sed 's/^package://' | tr -d '\r')
case "$APK" in
  */base.apk) ;;
  *) echo "ERR: unexpected pm path: $APK"; exit 1;;
esac
DIR="${APK%/base.apk}/lib/arm64"
if [ ! -d "$DIR" ]; then echo "ERR: lib dir not found: $DIR"; exit 1; fi
mkdir -p "$BK"
if [ ! -f "$BK/libmain.so.orig" ]; then
  cp -p "$DIR/libmain.so" "$BK/libmain.so.orig" || { echo "ERR: backup failed"; exit 1; }
  echo "backup: $(sha256sum "$BK/libmain.so.orig")"
fi
am force-stop $PKG
sleep 1
# temp file + mv: a crash mid-write can never leave a half-written libmain.so behind
cat "$T/libstandoff.so" > "$DIR/.pl.new" || { echo "ERR: write payload failed"; exit 1; }
cat "$T/libmain.so" > "$DIR/.lm.new" || { echo "ERR: write libmain failed"; exit 1; }
chmod 755 "$DIR/.pl.new" "$DIR/.lm.new"
chown system:system "$DIR/.pl.new" "$DIR/.lm.new" 2>/dev/null
chcon u:object_r:apk_data_file:s0 "$DIR/.pl.new" "$DIR/.lm.new" 2>/dev/null
mv -f "$DIR/.pl.new" "$DIR/$NAME"
mv -f "$DIR/.lm.new" "$DIR/libmain.so"
echo "$NAME" > "$BK/payload.name"
sync
echo "DIR=$DIR"
ls -laZ "$DIR/libmain.so" "$DIR/$NAME"
sha256sum "$DIR/libmain.so" "$DIR/$NAME"
rm -rf "$T"
"""

CLEANUP_SH = r"""#!/system/bin/sh
PKG=com.axlebolt.standoff2
BK=/data/local/tmp/standoff_backup
APK=$(pm path $PKG | head -n 1 | sed 's/^package://' | tr -d '\r')
case "$APK" in
  */base.apk) ;;
  *) echo "ERR: unexpected pm path: $APK"; exit 1;;
esac
DIR="${APK%/base.apk}/lib/arm64"
[ -f "$BK/libmain.so.orig" ] || { echo "ERR: no backup"; exit 1; }
# rename, not overwrite: the running game has libmain.so mapped and must not see its file change underneath
cp -f "$BK/libmain.so.orig" "$DIR/.lm.new"
chmod 755 "$DIR/.lm.new"
chown system:system "$DIR/.lm.new" 2>/dev/null
chcon u:object_r:apk_data_file:s0 "$DIR/.lm.new" 2>/dev/null
mv -f "$DIR/.lm.new" "$DIR/libmain.so"
NAME=$(cat "$BK/payload.name" 2>/dev/null)
[ -n "$NAME" ] && rm -f "$DIR/$NAME"
rm -f "$BK/payload.name"
sync
ls -la "$DIR" | head -12
sha256sum "$BK/libmain.so.orig" "$DIR/libmain.so"
echo '== вердикт'
A=$(sha256sum "$BK/libmain.so.orig" | cut -d' ' -f1)
B=$(sha256sum "$DIR/libmain.so" | cut -d' ' -f1)
[ "$A" = "$B" ] && echo 'libmain.so на диске: оригинал' || echo 'libmain.so на диске: НЕ оригинал'
[ -n "$NAME" ] && [ -e "$DIR/$NAME" ] && echo 'payload на диске: ещё лежит' || echo 'payload на диске: удалён'
PID=$(pidof $PKG 2>/dev/null || true)
if [ -z "$PID" ]; then echo 'игра не запущена: следующий старт будет чистым'; exit 0; fi
if [ -n "$NAME" ] && grep -q "$NAME" /proc/$PID/maps 2>/dev/null; then
  echo "мод в памяти (pid $PID): активен"
else
  echo "мод в памяти (pid $PID): не отображён"
fi
"""

RESTORE_SH = r"""#!/system/bin/sh
PKG=com.axlebolt.standoff2
BK=/data/local/tmp/standoff_backup
APK=$(pm path $PKG | head -n 1 | sed 's/^package://' | tr -d '\r')
case "$APK" in
  */base.apk) ;;
  *) echo "ERR: unexpected pm path: $APK"; exit 1;;
esac
DIR="${APK%/base.apk}/lib/arm64"
if [ ! -f "$BK/libmain.so.orig" ]; then echo "ERR: no backup at $BK/libmain.so.orig"; exit 1; fi
am force-stop $PKG
sleep 1
cp -f "$BK/libmain.so.orig" "$DIR/.lm.new" || { echo "ERR: restore libmain.so failed"; exit 1; }
chmod 755 "$DIR/.lm.new"
mv -f "$DIR/.lm.new" "$DIR/libmain.so"
NAME=$(cat "$BK/payload.name" 2>/dev/null)
[ -n "$NAME" ] && rm -f "$DIR/$NAME"
rm -f "$BK/payload.name"
chmod 755 "$DIR/libmain.so"
chown system:system "$DIR/libmain.so" 2>/dev/null
chcon u:object_r:apk_data_file:s0 "$DIR/libmain.so" 2>/dev/null
sync
ls -laZ "$DIR/libmain.so"
sha256sum "$DIR/libmain.so"
"""


def read_offsets_identity() -> tuple[int | None, int | None]:
    """Reads the expected libunity.so extent/size straight out of native/src/offsets.h (single source of truth)."""
    hdr = ROOT / "native" / "src" / "offsets.h"
    extent = size = None
    if not hdr.exists():
        return extent, size
    for line in hdr.read_text(encoding="utf-8", errors="replace").splitlines():
        line = line.split("//")[0]
        if "kLibUnityExtent" in line:
            m = re.search(r"=\s*(0x[0-9A-Fa-f]+|\d+)", line)
            if m:
                extent = int(m.group(1), 0)
        elif "kLibUnitySize" in line:
            m = re.search(r"=\s*(0x[0-9A-Fa-f]+|\d+)", line)
            if m:
                size = int(m.group(1), 0)
    return extent, size


def elf_identity(data: bytes) -> dict:
    """Size + max(p_vaddr + p_memsz) over PT_LOAD, i.e. exactly what main.cpp checks at runtime."""
    if data[:4] != b"\x7fELF" or data[4] != 2 or data[5] != 1:
        raise ValueError("not ELF64 little-endian")
    phoff = struct.unpack_from("<Q", data, 0x20)[0]
    phentsize, phnum = struct.unpack_from("<HH", data, 0x36)
    extent = 0
    loads = 0
    for i in range(phnum):
        p_type, _fl, _off, p_vaddr, _pa, _fs, p_memsz, _al = struct.unpack_from("<IIQQQQQQ", data, phoff + i * phentsize)
        if p_type == 1:  # PT_LOAD
            loads += 1
            extent = max(extent, p_vaddr + p_memsz)
    return {"size": len(data), "extent": extent, "loads": loads}


def sha256_local(p: pathlib.Path) -> str:
    h = hashlib.sha256()
    with open(p, "rb") as f:
        for chunk in iter(lambda: f.read(1 << 20), b""):
            h.update(chunk)
    return h.hexdigest()


class Adb:
    def __init__(self, serial: str | None):
        self.base = [ADB] + (["-s", serial] if serial else [])

    def run(self, args, timeout=120, check=False, capture=True):
        p = subprocess.run(self.base + args, capture_output=True, text=True, errors="replace", timeout=timeout)
        if check and p.returncode != 0:
            raise RuntimeError(f"adb {' '.join(args)} failed ({p.returncode}):\n{p.stdout}\n{p.stderr}")
        return p

    def root_sh(self, script_path: str, timeout=120):
        return self.run(["shell", f"su -c 'sh {script_path}'"], timeout=timeout)

    def push(self, local, remote):
        p = self.run(["push", str(local), remote], timeout=300)
        if p.returncode != 0:
            raise RuntimeError(f"adb push {local} failed:\n{p.stdout}\n{p.stderr}")


def ensure_device(adb: Adb):
    p = adb.run(["get-state"], timeout=20)
    if p.stdout.strip() != "device":
        print("device not connected / not authorized:", (p.stdout + p.stderr).strip())
        sys.exit(2)
    p = adb.run(["shell", "su -c id"], timeout=20)
    if "uid=0" not in p.stdout:
        print("root (su) is not available:", (p.stdout + p.stderr).strip())
        sys.exit(2)


ROOT_HELPERS = {
    "lib_dir": r"""PKG=com.axlebolt.standoff2
APK=$(pm path $PKG | head -n 1 | sed 's/^package://' | tr -d '\r')
case "$APK" in */base.apk) ;; *) echo "ERR: unexpected pm path: $APK"; exit 1;; esac
echo "DIR=${APK%/base.apk}/lib/arm64"
""",
    "dump_copy": r"""set -e
mkdir -p /data/local/tmp/standoff_dump
PKG=com.axlebolt.standoff2
APK=$(pm path $PKG | head -n 1 | sed 's/^package://' | tr -d '\r')
DIR="${APK%/base.apk}/lib/arm64"
cp -f "$DIR/libunity.so" /data/local/tmp/standoff_dump/libunity.so
cp -f "$DIR/libmain.so" /data/local/tmp/standoff_dump/libmain.so
chmod 644 /data/local/tmp/standoff_dump/*.so
stat -c '%n %s' /data/local/tmp/standoff_dump/*.so
""",
}


def detect_root(adb: "Adb") -> dict:
    info = {"adb_root": False, "su": False, "su_version": "", "selinux": "", "note": ""}
    p = adb.run(["shell", "id"], timeout=20)
    info["adb_root"] = "uid=0" in (p.stdout or "")
    p = adb.run(["shell", "su -c id"], timeout=25)
    info["su"] = "uid=0" in (p.stdout or "")
    p = adb.run(["shell", "su -v"], timeout=20)
    info["su_version"] = ((p.stdout or "") + (p.stderr or "")).strip().splitlines()[0] if ((p.stdout or "") + (p.stderr or "")).strip() else ""
    p = adb.run(["shell", "getenforce"], timeout=10)
    info["selinux"] = (p.stdout or "").strip()
    if info["adb_root"]:
        info["note"] = "adb root активен: полный root на всё время сессии adb"
    elif info["su"]:
        up = info["su_version"].upper()
        if any(k in up for k in ("MAGISK", "KERNELSU", "KSU", "APATCH")):
            info["note"] = f"su через {info['su_version']}: если выдан временно, исчезнет после ребута/закрытия сессии"
        else:
            info["note"] = "su работает, менеджер root не опознан"
    else:
        info["note"] = "root недоступен (ни adb root, ни su)"
    return info


def device_lib_dir(adb: "Adb") -> str | None:
    p = adb.run(["shell", f"su -c 'sh -c \"{ROOT_HELPERS['lib_dir']}\"'"], timeout=30)
    for line in (p.stdout or "").splitlines():
        if line.startswith("DIR="):
            return line[4:].strip()
    return None


def device_file_size(adb: "Adb", path: str) -> int | None:
    p = adb.run(["shell", f"su -c 'stat -c %s {path}'"], timeout=30)
    out = (p.stdout or "").strip().splitlines()
    if out and out[-1].strip().isdigit():
        return int(out[-1].strip())
    return None


def print_identity_check(device_size: int | None) -> bool:
    extent, size = read_offsets_identity()
    print(f"  offsets.h: libunity.so size={size if size is not None else '?'} "
          f"extent={hex(extent) if extent is not None else '?'}")
    if device_size is None:
        print("  device:    размер libunity.so прочитать не удалось")
        return False
    ok = size is not None and device_size == size
    print(f"  device:    libunity.so size={device_size} -> {'СОВПАДАЕТ' if ok else 'НЕ СОВПАДАЕТ'}")
    if not ok:
        print("  ВНИМАНИЕ: смещения в offsets.h сняты с другой сборки. Мод сам откажется работать")
        print("            (prologue check + extent check в bootstrap), но лучше пересобрать дамп.")
    return ok


def cmd_probe(args):
    adb = Adb(args.serial)
    p = adb.run(["get-state"], timeout=20)
    if (p.stdout or "").strip() != "device":
        print("device not connected / not authorized:", ((p.stdout or "") + (p.stderr or "")).strip())
        sys.exit(2)
    root = detect_root(adb)
    print("== root")
    for k in ("adb_root", "su", "su_version", "selinux", "note"):
        print(f"  {k}: {root[k]}")
    print("== package")
    p = adb.run(["shell", "dumpsys package com.axlebolt.standoff2 | grep -E 'versionName|versionCode|codePath|primaryCpuAbi' | head -6"], timeout=30)
    print((p.stdout or "").rstrip())
    lib_dir = device_lib_dir(adb)
    print("== native libs")
    print("  dir:", lib_dir or "не найден")
    if lib_dir:
        p = adb.run(["shell", f"su -c 'ls -laZ {lib_dir} | head -12'"], timeout=30)
        print((p.stdout or "").rstrip())
        size = device_file_size(adb, f"{lib_dir}/libunity.so")
        print_identity_check(size)
        main_size = device_file_size(adb, f"{lib_dir}/libmain.so")
        backup = device_file_size(adb, "/data/local/tmp/standoff_backup/libmain.so.orig")
        print(f"  libmain.so на устройстве: {main_size} байт; бэкап: {backup if backup is not None else 'НЕТ'}")
        if main_size is not None and backup is not None and main_size != backup:
            print("  состояние: мод установлен (libmain.so пропатчен)")
        elif main_size is not None and backup is not None:
            print("  состояние: libmain.so совпадает с бэкапом (мод не установлен / восстановлен)")
    if not root["adb_root"] and root["su"]:
        print("  восстановить оригинал (пока рут жив): python injector/deploy_adb.py --serial "
              f"{args.serial} restore")


def cmd_dump(args):
    adb = Adb(args.serial)
    ensure_device(adb)
    print("copying libunity.so + libmain.so to /data/local/tmp/standoff_dump ...")
    tmp = ROOT / "injector" / "_remote_dump_copy.sh"
    tmp.write_bytes(ROOT_HELPERS["dump_copy"].encode())
    adb.push(tmp, "/data/local/tmp/_dump_copy.sh")
    tmp.unlink()
    p = adb.run(["shell", "su -c 'sh /data/local/tmp/_dump_copy.sh'"], timeout=600)
    print((p.stdout or "").rstrip())
    if p.returncode != 0:
        print((p.stderr or "").rstrip())
        print("копирование не удалось (root?)")
        sys.exit(1)
    work = ROOT / "work"
    work.mkdir(parents=True, exist_ok=True)
    for name in ("libunity.so", "libmain.so"):
        target = work / name
        print(f"pulling {name} -> {target} ...")
        r = adb.run(["pull", f"/data/local/tmp/standoff_dump/{name}", str(target)], timeout=1800)
        if r.returncode != 0:
            print("pull failed:", ((r.stdout or "") + (r.stderr or "")).strip())
            sys.exit(1)
    uni = work / "libunity.so"
    try:
        ident = elf_identity(uni.read_bytes())
        print(f"== {uni}")
        print(f"  size={ident['size']} extent={hex(ident['extent'])} PT_LOAD={ident['loads']}")
        print_identity_check(ident["size"])
        extent, size = read_offsets_identity()
        if extent is not None and ident["extent"] != extent:
            print(f"  extent не совпадает с offsets.h ({hex(ident['extent'])} != {hex(extent)})")
    except Exception as exc:  # noqa: BLE001 - diagnostics command
        print("не удалось разобрать ELF:", exc)
    print("дальше: python dumpers/dump.py work/libunity.so -o dump_out")
    print("        python tools/index_dump.py")


def prepare_libmain(lib_name: str) -> bool:
    """Makes dist/libmain.so a loader for `lib_name`, patching work/libmain.so when the original is available."""
    work_main = ROOT / "work" / "libmain.so"
    if work_main.exists():
        import importlib.util

        spec = importlib.util.spec_from_file_location("patch_main", ROOT / "injector" / "patch_main.py")
        pm = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(pm)
        pm.patch(work_main, LOCAL_MAIN, lib_name)
        return True
    if LOCAL_MAIN.exists():
        if (lib_name + "\0").encode() in LOCAL_MAIN.read_bytes():
            return True
        print(f"dist/libmain.so не содержит имени '{lib_name}'.")
        print(f"  либо положи оригинал в work/libmain.so, либо перепатчи вручную:")
        print(f"  python injector/patch_main.py work/libmain.so dist/libmain.so --lib-name {lib_name}")
        return False
    return False


def push_script(adb: Adb, remote_name: str, text: str) -> None:
    tmp = ROOT / "injector" / ("_remote_" + remote_name)
    tmp.write_bytes(text.replace("\r\n", "\n").encode())
    adb.push(tmp, f"{REMOTE_DIR}/{remote_name}")
    tmp.unlink()
    adb.run(["shell", f"su -c 'chmod 755 {REMOTE_DIR}/{remote_name}'"], check=True)


def cmd_deploy(args):
    if not LOCAL_MOD.exists():
        print("missing dist/libstandoff.so (собери native/build.py)")
        sys.exit(2)
    payload_name = args.lib_name or ("lib" + __import__("secrets").token_hex(4) + ".so")
    if not payload_name.endswith(".so"):
        payload_name += ".so"
    if not prepare_libmain(payload_name):
        sys.exit(2)

    adb = Adb(args.serial)
    ensure_device(adb)
    root = detect_root(adb)
    print("root:", root["note"])
    lib_dir = device_lib_dir(adb)
    if lib_dir:
        size = device_file_size(adb, f"{lib_dir}/libunity.so")
        if not print_identity_check(size) and not args.force:
            print("deploy остановлен: устройство не совпадает со смещениями offsets.h (--force чтобы всё равно)")
            sys.exit(3)
    if args.temp_root:
        print("РЕЖИМ ВРЕМЕННОГО РУТА: всё делается одной сессией su, ничего не устанавливается.")
        print(f"  восстановить: python injector/deploy_adb.py --serial {args.serial} restore")
    print(f"payload будет установлен как: {payload_name}")

    adb.run(["shell", f"mkdir -p {REMOTE_DIR}"], check=True)
    adb.push(LOCAL_MAIN, f"{REMOTE_DIR}/libmain.so")
    adb.push(LOCAL_MOD, f"{REMOTE_DIR}/libstandoff.so")
    push_script(adb, "deploy.sh", DEPLOY_SH.replace("__PAYLOAD__", payload_name))
    push_script(adb, "restore.sh", RESTORE_SH)
    push_script(adb, "cleanup.sh", CLEANUP_SH)

    print("deploying via root (temporary file + rename, так что половинчатый libmain.so невозможен)...")
    p = adb.root_sh(f"{REMOTE_DIR}/deploy.sh", timeout=120)
    out = p.stdout + p.stderr
    print(out.rstrip())
    local_hashes = {"libmain.so": sha256_local(LOCAL_MAIN), payload_name: sha256_local(LOCAL_MOD)}
    remote_hashes = {}
    for line in out.splitlines():
        parts = line.split()
        if len(parts) == 2 and len(parts[0]) == 64 and parts[1].endswith(".so"):
            remote_hashes[pathlib.PurePosixPath(parts[1]).name] = parts[0]
    for name, h in local_hashes.items():
        got = remote_hashes.get(name)
        status = "OK" if got == h else f"MISMATCH (device={got})"
        print(f"  {name}: {h[:16]}... {status}")
        if got != h:
            print("deploy verification failed — выполни restore, чтобы вернуть игру в рабочее состояние")
            sys.exit(1)
    if args.no_launch:
        return

    adb.run(["logcat", "-c"], timeout=20)
    p = adb.run(["shell", f"cmd package resolve-activity --brief {PKG}"], timeout=30)
    comp = [l.strip() for l in p.stdout.splitlines() if "/" in l]
    if not comp:
        print("could not resolve launcher activity:", p.stdout, p.stderr)
        return
    print("launching", comp[-1])
    adb.run(["shell", "am", "start", "-n", comp[-1]], timeout=30)

    if args.cleanup_after > 0:
        print(f"жду {args.cleanup_after} с, затем возвращаю оригинальный libmain.so и удаляю payload с диска")
        print("  (процесс игры уже держит обе библиотеки в памяти, поэтому мод продолжает работать)")
        __import__("time").sleep(args.cleanup_after)
        p = adb.root_sh(f"{REMOTE_DIR}/cleanup.sh", timeout=120)
        print((p.stdout + p.stderr).rstrip())
        print("  дальше: следующий запуск игры будет без мода; для игры с модом — повтори deploy")
        return
    wait_logs(adb, args.wait)


def cmd_cleanup(args):
    adb = Adb(args.serial)
    ensure_device(adb)
    push_script(adb, "cleanup.sh", CLEANUP_SH)
    p = adb.root_sh(f"{REMOTE_DIR}/cleanup.sh", timeout=120)
    print((p.stdout + p.stderr).rstrip())


def wait_logs(adb: Adb, seconds: int):
    print(f"waiting up to {seconds}s for StandoffMod logs (Ctrl+C to stop)...")
    seen = set()
    deadline = __import__("time").monotonic() + seconds
    while __import__("time").monotonic() < deadline:
        p = adb.run(["logcat", "-d", "-s", "StandoffMod:V", "AndroidRuntime:E", "*:S"], timeout=30)
        for line in p.stdout.splitlines():
            if "StandoffMod" in line or "FATAL" in line or "AndroidRuntime" in line:
                if line not in seen:
                    seen.add(line)
                    print(line)
        __import__("time").sleep(1.5)


def cmd_restore(args):
    adb = Adb(args.serial)
    ensure_device(adb)
    p = adb.root_sh(f"{REMOTE_DIR}/restore.sh", timeout=120)
    print((p.stdout + p.stderr).rstrip())


def cmd_logs(args):
    adb = Adb(args.serial)
    p = adb.run(["logcat", "-d", "-t", str(args.n), "-s", "StandoffMod:V", "*:S"], timeout=30)
    print(p.stdout.rstrip())


def cmd_weigh(args):
    """Prints game RSS/CPU on the phone (does not touch the PC)."""
    adb = Adb(args.serial)
    p = adb.run(["shell", f"su -c 'for p in $(pidof {PKG}); do echo pid=$p; grep -E \"VmRSS|VmSize\" /proc/$p/status; done'"], timeout=30)
    print((p.stdout + p.stderr).rstrip())
    p = adb.run(["shell", "dumpsys meminfo | head -n 12"], timeout=30)
    print(p.stdout.rstrip())


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--serial", default=os.environ.get("ANDROID_SERIAL") or "197bae0")
    sub = ap.add_subparsers(dest="cmd", required=True)
    d = sub.add_parser("deploy")
    d.add_argument("--no-launch", action="store_true")
    d.add_argument("--wait", type=int, default=40)
    d.add_argument("--temp-root", action="store_true", help="root существует только в текущей сессии adb")
    d.add_argument("--force", action="store_true", help="деплоить даже если сборка не совпадает с offsets.h")
    d.add_argument("--lib-name", default=None, help="имя payload-библиотеки (по умолчанию случайное)")
    d.add_argument("--cleanup-after", type=int, default=0,
                   help="через N секунд вернуть оригинальный libmain.so и удалить payload (мод остаётся в памяти)")
    d.set_defaults(fn=cmd_deploy)
    pr = sub.add_parser("probe")
    pr.set_defaults(fn=cmd_probe)
    du = sub.add_parser("dump")
    du.set_defaults(fn=cmd_dump)
    cl = sub.add_parser("cleanup")
    cl.set_defaults(fn=cmd_cleanup)
    r = sub.add_parser("restore")
    r.set_defaults(fn=cmd_restore)
    l = sub.add_parser("logs")
    l.add_argument("-n", type=int, default=200)
    l.set_defaults(fn=cmd_logs)
    w = sub.add_parser("weigh")
    w.set_defaults(fn=cmd_weigh)
    args = ap.parse_args()
    args.fn(args)


if __name__ == "__main__":
    main()
