#!/usr/bin/env python3
"""Patches a libmain.so so that it loads our payload at startup - without ever needing a PT_NOTE segment.

Why the chain of strategies: the game's own libmain.so (measured on the device, build 1.2.0) has **no** PT_NOTE
program header, so the "repurpose PT_NOTE" trick the first version relied on simply has nothing to work with. The
patcher now tries several ways to get our code into the process and reports which one it used:

  1. ``note``     - the runtime-unused PT_NOTE phdr becomes PT_LOAD(R|X) with a dlopen stub, DT_RELACOUNT -> DT_INIT.
                    Zero runtime impact; only possible when the library keeps a note segment.
  3. ``ehframe``  - reuse the PT_GNU_EH_FRAME phdr for the stub segment. Costs this one library its fast unwind tables
                    (backtraces still work through the frame pointers), nothing else.
  4. ``relro``    - reuse PT_GNU_RELRO. Costs the RELRO mprotect of this library: .data.rel.ro stays writable.

The first strategy that applies wins unless ``--strategy`` forces one. Every structural assumption is checked, and a
strategy that does not fit is abandoned *before* any bytes are written, so a failed attempt never leaves a half-patched
file: the caller gets an exception and the original file is untouched.

Usage: python patch_main.py [src_libmain.so] [out_libmain.so] [--lib-name NAME] [--strategy auto|note|needed|ehframe|relro]
Defaults: work/libmain.so -> dist/libmain.so, payload name "libstandoff.so"

Verify the result with injector/verify_stub.py - it re-reads the ELF and checks the chosen strategy independently.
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
PT_GNU_EH_FRAME, PT_GNU_RELRO = 0x6474E550, 0x6474E552
PF_R, PF_X = 4, 1

DT_NULL, DT_STRTAB, DT_SYMTAB, DT_JMPREL, DT_PLTRELSZ = 0, 5, 6, 23, 2
DT_STRSZ, DT_INIT, DT_SYMBOLIC = 10, 12, 16
DT_RELACOUNT = 0x6FFFFFF9

# strategies in the order they are tried: the two that do not disturb anything the loader uses come first, ehframe
# costs one library its unwind tables, relro costs it the RELRO mprotect and is therefore the last resort
STRATEGIES = ("note", "append", "ehframe", "relro")
SLOT_OF = {"note": PT_NOTE, "ehframe": PT_GNU_EH_FRAME, "relro": PT_GNU_RELRO}


def ar_adr(rd: int, insn_va: int, target_va: int) -> int:
    imm = target_va - insn_va
    assert imm % 4 == 0
    assert -(1 << 20) <= imm < (1 << 20), "adr out of range"
    immlo = (imm >> 0) & 0x3
    immhi = (imm >> 2) & 0x7FFFF
    return 0x10000000 | (immlo << 29) | (immhi << 5) | (rd & 31)


def ar_bl(insn_va: int, target_va: int) -> int:
    # AArch64: the branch offset is relative to the instruction itself (PC), not PC+4 as on ARM32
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
    if shoff == 0 or shnum == 0:
        return []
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


def v2o(phdrs, va):
    for p in phdrs:
        if p["type"] == PT_LOAD and p["va"] <= va < p["va"] + p["fs"]:
            return p["off"] + (va - p["va"])
    raise ValueError(f"vaddr {va:#x} not mapped by any PT_LOAD")


def dynamic_entries(d, phdrs):
    dyn = next(p for p in phdrs if p["type"] == PT_DYNAMIC)
    out = []
    for i in range(dyn["fs"] // 16):
        off = dyn["off"] + i * 16
        tag, val = struct.unpack_from("<qQ", d, off)
        out.append((off, tag, val))
        if tag == DT_NULL:
            break
    return dyn, out


def dyn_tags(entries):
    return {t: v for _, t, v in entries if t != DT_NULL}


def phdr_gap(d, phoff, phentsize, phnum, phdrs, secs) -> int:
    """File offset of the first byte after the program header table that already holds something."""
    table_end = phoff + phnum * phentsize
    candidates = []
    for s in secs:
        if s["size"] and s["off"] >= table_end:
            candidates.append(s["off"])
    for p in phdrs:
        if p["fs"] and p["off"] >= table_end:
            candidates.append(p["off"])
    shoff, = struct.unpack_from("<Q", d, 0x28)
    if shoff >= table_end:
        candidates.append(shoff)
    if not candidates:
        raise AssertionError("после таблицы phdr нет данных — не могу проверить, что там свободно")
    return min(candidates)


def find_dlopen_plt(d, phdrs, secs):
    dyn, entries = dynamic_entries(d, phdrs)
    tags = dyn_tags(entries)
    for need in (DT_SYMTAB, DT_STRTAB, DT_JMPREL, DT_PLTRELSZ):
        assert need in tags, f"DT tag {need:#x} missing"
    symtab = v2o(phdrs, tags[DT_SYMTAB])
    strtab = v2o(phdrs, tags[DT_STRTAB])
    jmprel = v2o(phdrs, tags[DT_JMPREL])
    nrel = tags[DT_PLTRELSZ] // 24
    plt = next(s for s in secs if s["name"] == ".plt")
    syms = []
    got_slots = []
    for k in range(nrel):
        r_offset, r_info, _ = struct.unpack_from("<QQq", d, jmprel + k * 24)
        sym_idx = r_info >> 32
        st_name, = struct.unpack_from("<I", d, symtab + sym_idx * 24)
        syms.append(cstr(d, strtab + st_name))
        got_slots.append(r_offset)
    assert "dlopen" in syms, f"dlopen not imported by libmain (imports: {syms})"
    idx = syms.index("dlopen")
    # lld PLT layout: 0x20-byte PLT0 header (stub + 4 nops) followed by 16 bytes per .rela.plt entry in order.
    # Verify against the GOT slot the PLT stub itself references: adrp x16, page; ldr x17, [x16, #off]; br x17.
    for cand in range(plt["addr"], plt["addr"] + plt["size"] - 16, 16):
        w0, w1, w2, w3 = struct.unpack_from("<IIII", d, v2o(phdrs, cand))
        if (w0 & 0x9F00001F) != 0x90000010 or (w1 & 0xFFC003FF) != 0xF9400211 or (w3 & 0xFFFFFC1F) != 0xD61F0000:
            continue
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
    insns = [
        0xA9BF7BFD,  # stp x29, x30, [sp, #-16]!
        0x910003FD,  # mov x29, sp
        ar_adr(0, stub_va + 2 * 4, stub_va + 7 * 4),  # adr x0, payload_lib
        0x52800041,  # movz w1, #RTLD_NOW (2)
        ar_bl(stub_va + 4 * 4, dlopen_plt),           # bl dlopen@plt
        0xA8C17BFD,  # ldp x29, x30, [sp], #16
        0xD65F03C0,  # ret
    ]
    code = b"".join(struct.pack("<I", w) for w in insns) + payload_lib
    if len(code) > PAGE_ALIGN:
        raise AssertionError("payload name too long for one page")
    return code


def choose_placement(phdrs, file_size: int) -> tuple:
    """Returns (file_offset, vaddr) for a new segment: 16K aligned, above everything already mapped/loaded."""
    load_end = max(p["va"] + p["ms"] for p in phdrs if p["type"] == PT_LOAD)
    va = max(NEW_VA_FLOOR, (load_end + PAGE_ALIGN - 1) // PAGE_ALIGN * PAGE_ALIGN)
    off = max(file_size, PAGE_ALIGN)
    off = (off + PAGE_ALIGN - 1) // PAGE_ALIGN * PAGE_ALIGN
    assert va % PAGE_ALIGN == off % PAGE_ALIGN, "segment offset/vaddr are not congruent"
    return off, va


def _apply_slot_stub(d, phdrs, secs, kind, lib_name) -> dict:
    """Stub strategy: repurpose a spare phdr into PT_LOAD(R|X), point DT_INIT at the stub."""
    if kind == "append":
        phoff, phentsize, phnum, _ = parse_elf(d)
        gap = phdr_gap(d, phoff, phentsize, phnum, phdrs, secs)
        table_end = phoff + phnum * phentsize
        assert gap - table_end >= phentsize, (
            f"после таблицы phdr свободно всего {gap - table_end} байт, нужно {phentsize}")
        slot = dict(idx=phnum, hdr=table_end)
    else:
        slot = next((p for p in phdrs if p["type"] == SLOT_OF[kind]), None)
        assert slot is not None, f"в файле нет подходящего phdr для стратегии {kind}"
    plt_va, plt_idx, _ = find_dlopen_plt(d, phdrs, secs)
    new_off, new_va = choose_placement(phdrs, len(d))
    stub = build_stub(plt_va, new_va, lib_name.encode() + b"\x00")

    dyn, entries = dynamic_entries(d, phdrs)
    hit = None
    for off, tag, val in entries:
        if tag == DT_RELACOUNT:
            hit = (off, "DT_RELACOUNT", val)
            break
    if hit is None:
        for off, tag, val in entries:
            if tag == DT_SYMBOLIC:
                hit = (off, "DT_SYMBOLIC", val)
                break
    assert hit is not None, "не нашёл свободную запись в .dynamic (ни DT_RELACOUNT, ни DT_SYMBOLIC)"

    struct.pack_into("<IIQQQQQQ", d, slot["hdr"], PT_LOAD, PF_R | PF_X, new_off, new_va, new_va,
                     len(stub), len(stub), PAGE_ALIGN)
    if kind == "append":
        phnum, = struct.unpack_from("<H", d, 0x38)
        struct.pack_into("<H", d, 0x38, phnum + 1)
    struct.pack_into("<QQ", d, hit[0], DT_INIT, new_va)
    if len(d) < new_off:
        d.extend(b"\x00" * (new_off - len(d)))
    d.extend(stub)
    return dict(strategy=kind, slot=slot["idx"], off=new_off, va=new_va, size=len(stub),
                dyn_entry=hit[1], plt=plt_va, plt_idx=plt_idx)


def already_patched(data: bytes) -> bool:
    """True when DT_INIT already points at a small segment above the null page - our own stub is in this file."""
    try:
        d = bytearray(data)
        _, _, _, phdrs = parse_elf(d)
        init = dyn_tags(dynamic_entries(d, phdrs)[1]).get(DT_INIT, 0)
        if not init:
            return False
        for p in phdrs:
            if p["type"] == PT_LOAD and p["va"] == init and p["fs"] <= 0x400 and p["va"] >= NEW_VA_FLOOR:
                return True
    except (AssertionError, ValueError, StopIteration):
        return False
    return False


def repatch_in_place(data: bytes, lib_name: str) -> tuple:
    """Re-points an already patched library at a new payload name, without touching its structure.

    The stub segment from an earlier deploy stays where it is; only its `adr` string is rewritten (the segment is
    extended at the end of the file when the new name does not fit). Used when the device file is patched and the
    pristine library cannot be found in any APK - otherwise the only way forward would be a reinstall.
    """
    d = bytearray(data)
    _, _, _, phdrs = parse_elf(d)
    tags = dyn_tags(dynamic_entries(d, phdrs)[1])
    init = tags.get(DT_INIT, 0)
    assert init, "файл не пропатчен (нет DT_INIT)"
    seg = next((p for p in phdrs if p["type"] == PT_LOAD and p["va"] == init and p["fs"] <= 0x400), None)
    assert seg is not None, "DT_INIT указывает не на наш стаб"
    str_va = None
    for i in range(seg["fs"] // 4):
        w, = struct.unpack_from("<I", d, seg["off"] + i * 4)
        if (w & 0x9F000000) != 0x10000000:
            continue
        imm = ((w >> 5) & 0x7FFFF) << 2 | ((w >> 29) & 3)
        if imm & (1 << 20):
            imm -= 1 << 21
        target = seg["va"] + i * 4 + imm
        if seg["va"] <= target < seg["va"] + seg["fs"]:
            str_va = target
            break
    assert str_va is not None, "в стабе нет adr на имя библиотеки"
    str_off = seg["off"] + (str_va - seg["va"])
    name = lib_name.encode() + b"\x00"
    need_end = str_off + len(name)
    if need_end <= seg["off"] + seg["fs"]:
        d[str_off:seg["off"] + seg["fs"]] = b"\x00" * (seg["off"] + seg["fs"] - str_off)
    else:
        assert seg["off"] + seg["fs"] == len(d), "стаб не в конце файла, расширить сегмент нельзя"
        d.extend(b"\x00" * (need_end - len(d)))
    d[str_off:need_end] = name
    new_size = need_end - seg["off"]
    struct.pack_into("<QQ", d, seg["hdr"] + 32, new_size, new_size)   # p_filesz, p_memsz
    return bytes(d), dict(strategy="repatch", va=seg["va"], off=seg["off"], size=new_size, str_off=str_off)


def patch_bytes(data: bytes, lib_name: str, strategy: str = "auto") -> tuple:
    """Returns (patched_bytes, info). Raises when no strategy fits; the input is never modified."""
    assert not already_patched(data), (
        "файл уже пропатчен нашим загрузчиком (DT_INIT указывает на стаб). Бери оригинал из base.apk игры: "
        "после успешного деплоя файл на диске - это уже патченная версия")
    order = STRATEGIES if strategy == "auto" else (strategy,)
    errors = []
    for kind in order:
        d = bytearray(data)
        _, _, _, phdrs = parse_elf(d)
        secs = sections(d)
        try:
            info = _apply_slot_stub(d, phdrs, secs, kind, lib_name)
            return bytes(d), info
        except (AssertionError, ValueError, StopIteration, KeyError) as e:
            errors.append(f"{kind}: {e}")
    raise AssertionError("ни одна стратегия не подошла:\n  " + "\n  ".join(errors))


def patch(src: pathlib.Path, out: pathlib.Path, lib_name: str = DEFAULT_LIB, strategy: str = "auto") -> dict:
    data, info = patch_bytes(pathlib.Path(src).read_bytes(), lib_name, strategy)
    out.parent.mkdir(parents=True, exist_ok=True)
    out.write_bytes(data)
    print(f"patched {src} -> {out}")
    print(f"  стратегия: {info['strategy']} (phdr[{info['slot']}])")
    print(f"  phdr[{info['slot']}] -> PT_LOAD off={info['off']:#x} va={info['va']:#x} size={info['size']} "
          f"align={PAGE_ALIGN:#x}")
    print(f"  {info['dyn_entry']} -> DT_INIT={info['va']:#x}")
    print(f"  dlopen@plt={info['plt']:#x} (rela.plt index {info['plt_idx']})")
    print(f"  payload library name: {lib_name}")
    print(f"  new file size {len(data)} ({len(data):#x})")
    return info


def main() -> int:
    ap = argparse.ArgumentParser(
        description="Кладёт загрузчик payload в libmain.so, чтобы игра сама поднимала мод при старте.",
        epilog="пример: python injector/patch_main.py work/libmain.so dist/libmain.so --lib-name lib1a2b3c4d.so",
    )
    ap.add_argument("src", nargs="?", type=pathlib.Path, default=DEFAULT_SRC, help="оригинальный libmain.so")
    ap.add_argument("dst", nargs="?", type=pathlib.Path, default=DEFAULT_OUT, help="куда записать патченный файл")
    ap.add_argument("--lib-name", default=DEFAULT_LIB, help="имя payload-библиотеки, которую грузит загрузчик")
    ap.add_argument("--repatch", action="store_true",
                    help="файл уже пропатчен: переписать имя payload в существующем стабе")
    ap.add_argument("--strategy", default="auto", choices=("auto",) + STRATEGIES,
                    help="auto = первая подходящая; можно заставить конкретную")
    a = ap.parse_args()
    lib_name = a.lib_name if a.lib_name.endswith(".so") else a.lib_name + ".so"
    if not a.src.exists():
        print(f"нет входного файла: {a.src}")
        print("  положи оригинальный libmain.so (вытащи из base.apk игры) или укажи путь первым аргументом")
        return 2
    try:
        if a.repatch:
            data, info = repatch_in_place(pathlib.Path(a.src).read_bytes(), lib_name)
            a.dst.parent.mkdir(parents=True, exist_ok=True)
            a.dst.write_bytes(data)
            print(f"repatch {a.src} -> {a.dst}")
            print(f"  стаб va={info['va']:#x} off={info['off']:#x}, новый размер сегмента {info['size']}, имя {lib_name}")
            return 0
        patch(a.src, a.dst, lib_name, a.strategy)
    except AssertionError as e:
        print(f"не удалось: {e}")
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
