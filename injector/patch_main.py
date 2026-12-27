"""Patches libmain.so of Standoff 2 1.2.0 so that its DT_INIT calls dlopen("libstandoff.so", RTLD_NOW).

Approach (no extra dependencies, pure struct patching):
  * the PT_NOTE program header (Android ident + build-id notes, unused at runtime) is repurposed into a PT_LOAD
    (R|X) segment placed at file offset 0x4000 / vaddr 0x10000 (4K- and 16K-page congruent);
  * the segment holds a tiny ARM64 stub:  adrp/add x0, "libstandoff.so"; mov w1, #2; bl dlopen@plt; ret
  * the DT_RELACOUNT dynamic entry is replaced with DT_INIT pointing at the stub (the reloc-count hint is only
    an optimisation for the linker, dropping it is harmless).

Usage: python patch_main.py [src_libmain.so] [out_libmain.so] [--lib-name NAME]
Defaults: work/libmain.so -> dist/libmain.so, payload name "libstandoff.so"

--lib-name changes the string the loader stub passes to dlopen. A randomised name removes the single most obvious
name-based signature ("libstandoff.so" in the native lib dir and in /proc/self/maps); the injector app generates a
random one per deploy.

Segment placement is computed, not hardcoded: the stub goes to a fresh page-aligned vaddr above the last PT_LOAD and
a file offset aligned to 16 KB, so it works for any libmain.so size (the previous fixed NEW_VA=0x10000 collided with
anything whose load_end exceeded 64 KB).
"""
import argparse
import pathlib
import struct
import sys

ROOT = pathlib.Path(__file__).resolve().parent.parent
DEFAULT_SRC = ROOT / "work" / "libmain.so"
DEFAULT_OUT = ROOT / "dist" / "libmain.so"

PAGE_ALIGN = 0x4000          # 16 KB: required by Android 15+ devices and harmless below that
NEW_VA_FLOOR = 0x10000       # keep clear of the null page / linker reserved area
RTLD_NOW = 2
DEFAULT_LIB = "libstandoff.so"

PT_LOAD, PT_DYNAMIC, PT_NOTE = 1, 2, 4
PF_R, PF_X = 4, 1
DT_INIT, DT_SYMTAB, DT_STRTAB, DT_JMPREL, DT_PLTRELSZ, DT_RELACOUNT = 12, 6, 5, 23, 2, 0x6FFFFFF9


def ar_adr(rd: int, insn_va: int, target_va: int) -> int:
    imm = target_va - insn_va
    assert imm % 4 == 0
    assert -(1 << 20) <= imm < (1 << 20), "adr out of range"
    immlo = (imm >> 0) & 0x3
    immhi = (imm >> 2) & 0x7FFFF
    return 0x10000000 | (immlo << 29) | (immhi << 5) | (rd & 31)


def ar_bl(insn_va: int, target_va: int) -> int:
    imm = target_va - insn_va
    assert imm % 4 == 0
    imm26 = (imm >> 2) & 0x03FFFFFF
    return 0x94000000 | imm26


def parse_elf(d):
    assert d[:4] == b"\x7fELF" and d[4] == 2 and d[5] == 1, "not ELF64 LE"
    e_machine, = struct.unpack_from("<H", d, 0x12)
    assert e_machine == 183, "not AArch64"
    phoff, = struct.unpack_from("<Q", d, 0x20)
    phentsize, phnum = struct.unpack_from("<HH", d, 0x36)
    phdrs = []
    for i in range(phnum):
        t, fl, off, va, pa, fs, ms, al = struct.unpack_from("<IIQQQQQQ", d, phoff + i * phentsize)
        phdrs.append(dict(idx=i, type=t, flags=fl, off=off, va=va, pa=pa, fs=fs, ms=ms, al=al, hdr=phoff + i * phentsize))
    return phoff, phentsize, phnum, phdrs


def sections(d):
    shoff, = struct.unpack_from("<Q", d, 0x28)
    shentsize, shnum, shstrndx = struct.unpack_from("<HHH", d, 0x3A)
    out = []
    for i in range(shnum):
        nm, typ, flags, addr, off, size, link, info, align, entsize = struct.unpack_from("<IIQQQQIIQQ", d, shoff + i * shentsize)
        out.append(dict(name_off=nm, type=typ, flags=flags, addr=addr, off=off, size=size, link=link, info=info, entsize=entsize))
    strtab_off = out[shstrndx]["off"]
    for s in out:
        e = d.index(b"\x00", strtab_off + s["name_off"])
        s["name"] = d[strtab_off + s["name_off"]:e].decode("latin1")
    return out


def cstr(d, off):
    return d[off:d.index(b"\x00", off)].decode("latin1")


def find_dlopen_plt(d, phdrs, secs):
    dyn = next(p for p in phdrs if p["type"] == PT_DYNAMIC)
    tags = {}
    for i in range(dyn["fs"] // 16):
        tag, val = struct.unpack_from("<qQ", d, dyn["off"] + i * 16)
        if tag == 0:
            break
        tags[tag] = val
    for need in (DT_SYMTAB, DT_STRTAB, DT_JMPREL, DT_PLTRELSZ):
        assert need in tags, f"DT tag {need:#x} missing"
    # vaddr -> file offset
    def v2o(va):
        for p in phdrs:
            if p["type"] == PT_LOAD and p["va"] <= va < p["va"] + p["fs"]:
                return p["off"] + (va - p["va"])
        raise ValueError(f"vaddr {va:#x} not mapped")

    symtab = v2o(tags[DT_SYMTAB])
    strtab = v2o(tags[DT_STRTAB])
    jmprel = v2o(tags[DT_JMPREL])
    nrel = tags[DT_PLTRELSZ] // 24
    plt = next(s for s in secs if s["name"] == ".plt")
    syms = []
    got_slots = []
    for k in range(nrel):
        r_offset, r_info, r_addend = struct.unpack_from("<QQq", d, jmprel + k * 24)
        sym_idx = r_info >> 32
        st_name, = struct.unpack_from("<I", d, symtab + sym_idx * 24)
        syms.append(cstr(d, strtab + st_name))
        got_slots.append(r_offset)
    assert "dlopen" in syms, f"dlopen not imported by libmain (imports: {syms})"
    idx = syms.index("dlopen")
    # lld PLT layout: 0x20-byte PLT0 header (stub + 4 nops) followed by 16 bytes per .rela.plt entry in order.
    plt_va = plt["addr"] + 0x20 + 16 * idx
    # Verify against the GOT slot referenced by the stub itself: adrp x16, page; ldr x17, [x16, #off]; br x17.
    for cand in range(plt["addr"], plt["addr"] + plt["size"] - 16, 16):
        w0, w1, w2, w3 = struct.unpack_from("<IIII", d, v2o(cand))
        if (w0 & 0x9F00001F) != 0x90000010 or (w1 & 0xFFC003FF) != 0xF9400211 or (w3 & 0xFFFFFC1F) != 0xD61F0000:
            continue  # not a PLT entry (PLT0 header has stp x16,x30)
        immlo = (w0 >> 29) & 3
        immhi = (w0 >> 5) & 0x7FFFF
        imm = (immhi << 2) | immlo
        if imm & (1 << 20):
            imm -= 1 << 21
        page = (cand & ~0xFFF) + (imm << 12)
        got = page + (((w1 >> 10) & 0xFFF) << 3)
        if got == got_slots[idx]:
            return cand, idx, syms
    raise AssertionError(f"could not locate dlopen@plt (GOT slot {got_slots[idx]:#x})")


def build_stub(dlopen_plt, stub_va, payload_lib: bytes):
    insns = []
    insns.append(0xA9BF7BFD)  # stp x29, x30, [sp, #-16]!
    insns.append(0x910003FD)  # mov x29, sp
    str_va = stub_va + 7 * 4  # after 7 instructions
    insns.append(ar_adr(0, stub_va + 2 * 4, str_va))  # adr x0, payload_lib   (insn index 2)
    insns.append(0x52800041)  # movz w1, #RTLD_NOW (2)                              (insn index 3)
    insns.append(ar_bl(stub_va + 4 * 4, dlopen_plt))  # bl dlopen@plt        (insn index 4)
    insns.append(0xA8C17BFD)  # ldp x29, x30, [sp], #16
    insns.append(0xD65F03C0)  # ret
    code = b"".join(struct.pack("<I", w) for w in insns) + payload_lib
    if len(code) > PAGE_ALIGN:
        raise AssertionError("payload name too long for one page")
    return code


def choose_placement(phdrs, file_size: int) -> tuple[int, int]:
    """Returns (file_offset, vaddr) for the new segment: page aligned above everything currently mapped/loaded."""
    load_end = max(p["va"] + p["ms"] for p in phdrs if p["type"] == PT_LOAD)
    va = max(NEW_VA_FLOOR, (load_end + PAGE_ALIGN - 1) // PAGE_ALIGN * PAGE_ALIGN)
    off = max(file_size, PAGE_ALIGN)
    off = (off + PAGE_ALIGN - 1) // PAGE_ALIGN * PAGE_ALIGN
    # p_offset and p_vaddr must be congruent modulo the page size; both are page aligned here.
    assert va % PAGE_ALIGN == off % PAGE_ALIGN, "segment offset/vaddr are not congruent"
    return off, va


def patch(src: pathlib.Path, out: pathlib.Path, lib_name: str = DEFAULT_LIB) -> None:
    d = bytearray(src.read_bytes())
    phoff, phentsize, phnum, phdrs = parse_elf(d)
    secs = sections(d)
    new_off, new_va = choose_placement(phdrs, len(d))
    payload_lib = lib_name.encode() + b"\x00"

    note = next((p for p in phdrs if p["type"] == PT_NOTE), None)
    assert note is not None, (
        "no PT_NOTE program header to repurpose - the library was probably linked with -Wl,--build-id=none; "
        "rebuild without it (native/build.py does) or patch a library that keeps the build-id note")
    # Prefer the first PT_NOTE (Android ident/build-id); either is unused at runtime.
    plt_va, plt_idx, syms = find_dlopen_plt(d, phdrs, secs)
    stub = build_stub(plt_va, new_va, payload_lib)
    note_off = note["off"]

    # 1) PT_NOTE -> PT_LOAD(R|X)
    struct.pack_into("<IIQQQQQQ", d, note["hdr"], PT_LOAD, PF_R | PF_X, new_off, new_va, new_va, len(stub), len(stub), PAGE_ALIGN)

    # 2) DT_RELACOUNT -> DT_INIT
    dyn = next(p for p in phdrs if p["type"] == PT_DYNAMIC)
    hit = None
    for i in range(dyn["fs"] // 16):
        tag, val = struct.unpack_from("<qQ", d, dyn["off"] + i * 16)
        if tag == DT_RELACOUNT:
            hit = dyn["off"] + i * 16
            break
    assert hit is not None, "DT_RELACOUNT not found"
    old = struct.unpack_from("<QQ", d, hit)
    struct.pack_into("<QQ", d, hit, DT_INIT, new_va)

    # 3) append the stub at the chosen offset
    if len(d) < new_off:
        d.extend(b"\x00" * (new_off - len(d)))
    d.extend(stub)
    out.parent.mkdir(parents=True, exist_ok=True)
    out.write_bytes(bytes(d))
    print(f"patched {src} -> {out}")
    print(f"  PT_NOTE phdr[{note['idx']}] off={note_off:#x} -> PT_LOAD off={new_off:#x} va={new_va:#x} size={len(stub)} align={PAGE_ALIGN:#x}")
    print(f"  dynamic[{(hit - dyn['off']) // 16}] DT_RELACOUNT({old[1]}) -> DT_INIT={new_va:#x}")
    print(f"  payload library name: {lib_name}")
    print(f"  dlopen@plt={plt_va:#x} (rela.plt index {plt_idx})")
    print(f"  new file size {len(d)} ({len(d):#x})")


def main() -> int:
    ap = argparse.ArgumentParser(
        description="Кладёт стаб-загрузчик в libmain.so, чтобы игра сама подгружала payload при старте.",
        epilog="пример: python injector/patch_main.py work/libmain.so dist/libmain.so --lib-name lib1a2b3c4d.so",
    )
    ap.add_argument("src", nargs="?", type=pathlib.Path, default=DEFAULT_SRC, help="оригинальный libmain.so")
    ap.add_argument("dst", nargs="?", type=pathlib.Path, default=DEFAULT_OUT, help="куда записать патченный файл")
    ap.add_argument("--lib-name", default=DEFAULT_LIB, help="имя payload-библиотеки, которую грузит стаб")
    a = ap.parse_args()
    lib_name = a.lib_name if a.lib_name.endswith(".so") else a.lib_name + ".so"
    if not a.src.exists():
        print(f"нет входного файла: {a.src}")
        print("  положи оригинальный libmain.so (вытащи из base.apk игры) или укажи путь первым аргументом")
        return 2
    patch(a.src, a.dst, lib_name)
    return 0


if __name__ == "__main__":
    sys.exit(main())
