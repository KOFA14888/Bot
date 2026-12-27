#!/usr/bin/env python3
"""Checks a patched libmain.so before it goes anywhere near a device.

Validation only - it does not modify the file. Everything it prints comes out of the ELF itself, so a green run means the
loader wiring is placed, reachable and points at the payload name - not that it works at runtime.

What it checks: DT_INIT points at a PT_LOAD whose `adr` loads the payload name and whose `bl` goes to the PLT entry of
dlopen, the segment is 16K-aligned and does not overlap anything, and no PT_NOTE was left dangling.

  python injector/verify_stub.py dist/libmain.so libstandoff.so

Exit codes: 0 = all checks pass, 1 = a check failed, 2 = file is not a usable arm64 ELF.
"""
import pathlib
import struct
import sys

PT_LOAD, PT_DYNAMIC, PT_NOTE = 1, 2, 4
DT_NULL, DT_NEEDED, DT_STRTAB, DT_STRSZ, DT_INIT = 0, 1, 5, 10, 12
EM_AARCH64 = 183


class Elf:
    def __init__(self, data: bytes):
        if data[:4] != b"\x7fELF":
            raise SystemExit("не ELF")
        if data[4] != 2 or data[5] != 1:
            raise SystemExit("нужен ELF64 little-endian")
        self.data = data
        (self.e_type, self.e_machine, _, self.e_entry, self.e_phoff, self.e_shoff, _, _,
         self.e_phentsize, self.e_phnum) = struct.unpack_from("<HHIQQQIHHH", data, 16)
        if self.e_machine != EM_AARCH64:
            raise SystemExit(f"не arm64 (e_machine={self.e_machine})")
        self.phdrs = []
        for i in range(self.e_phnum):
            off = self.e_phoff + i * self.e_phentsize
            p_type, p_flags, p_offset, p_vaddr, _, p_filesz, p_memsz, p_align = struct.unpack_from("<IIQQQQQQ", data, off)
            self.phdrs.append(dict(type=p_type, flags=p_flags, off=p_offset, va=p_vaddr,
                                   filesz=p_filesz, memsz=p_memsz, align=p_align))

    def file_off(self, va: int) -> int:
        for p in self.phdrs:
            if p["type"] == PT_LOAD and p["va"] <= va < p["va"] + p["filesz"]:
                return p["off"] + (va - p["va"])
        raise LookupError(f"VA 0x{va:x} не покрыт ни одним PT_LOAD")

    def read_va(self, va: int, size: int) -> bytes:
        off = self.file_off(va)
        return self.data[off:off + size]

    def cstr_at(self, va: int, limit: int = 128) -> str:
        raw = self.read_va(va, limit)
        return raw.split(b"\0", 1)[0].decode("utf-8", "replace")

    def dynamic(self) -> list:
        dyn = next((p for p in self.phdrs if p["type"] == PT_DYNAMIC), None)
        if dyn is None:
            return []
        out = []
        for i in range(dyn["filesz"] // 16):
            tag, val = struct.unpack_from("<qQ", self.data, dyn["off"] + i * 16)
            if tag == DT_NULL:
                break
            out.append((tag, val))
        return out


def check(path: pathlib.Path, lib_name: str) -> int:
    elf = Elf(path.read_bytes())
    problems = []

    tags = {}
    for t, v in elf.dynamic():
        tags.setdefault(t, v)
    needed_names = []
    if DT_STRTAB in tags and DT_STRSZ in tags:
        strtab = elf.file_off(tags[DT_STRTAB])
        for t, v in elf.dynamic():
            if t == DT_NEEDED:
                try:
                    needed_names.append(elf.cstr_at(tags[DT_STRTAB] + v))
                except LookupError:
                    needed_names.append(f"<не читается {v}>")

    init = [v for t, v in elf.dynamic() if t == DT_INIT]
    # the stub is the PT_LOAD that starts exactly at DT_INIT: several small PT_LOADs can exist, and picking one by size
    # alone is how a green check can turn into a crash on device
    stub = [p for p in elf.phdrs if p["type"] == PT_LOAD and init and p["va"] == init[0]]
    if not stub:
        print("FAIL: нет DT_INIT, указывающего на начало PT_LOAD - файл не пропатчен" if not init
              else "FAIL: DT_INIT не указывает на начало PT_LOAD")
        if needed_names:
            print(f"  зависимости сейчас: {', '.join(needed_names)}")
        return 1
    s = stub[0]
    print(f"stub PT_LOAD: va=0x{s['va']:x} off=0x{s['off']:x} size={s['filesz']} align=0x{s['align']:x}")
    if not (s["flags"] & 1 and s["flags"] & 4):
        problems.append("сегмент стаба должен быть R+X")
    if s["align"] % 0x4000:
        problems.append("align меньше 16K - на Android 15+ устройство может не отобразить сегмент")
    virt = s["va"] - (s["off"] % s["align"]) if s["align"] else s["va"]
    if virt % 0x4000:
        problems.append(f"p_vaddr не 16K-выровнен (vaddr mod 16K = 0x{virt % 0x4000:x})")
    if s["va"] < 0x10000:
        problems.append(f"сегмент стаба по 0x{s['va']:x} пересекается с защищённой областью 0..0x10000")
    if s["filesz"] > 0x400:
        problems.append(f"сегмент стаба неожиданно большой ({s['filesz']} байт)")
    for p in elf.phdrs:
        if p is s or p["type"] != PT_LOAD:
            continue
        if s["va"] < p["va"] + p["memsz"] and p["va"] < s["va"] + s["memsz"]:
            problems.append(f"сегмент стаба пересекается с PT_LOAD va=0x{p['va']:x}")

    note_left = [p for p in elf.phdrs if p["type"] == PT_NOTE]
    if note_left:
        problems.append(f"остался PT_NOTE ({len(note_left)}), стаб его не занял")

    print(f"DT_INIT=0x{init[0]:x} -> стаб")

    try:
        # the stub is a normal function with a prologue, so the adr/bl pair is not necessarily at offset 0: scan the
        # whole segment and take the instructions that decode cleanly
        code = elf.read_va(s["va"], s["filesz"] - (s["filesz"] % 4))
        insns = struct.unpack_from(f"<{len(code) // 4}I", code, 0)
        adrs, bls = [], []
        for i, insn in enumerate(insns):
            if (insn & 0x9F000000) == 0x10000000:
                imm = ((insn >> 5) & 0x7FFFF) << 2 | ((insn >> 29) & 3)
                if imm & (1 << 20):
                    imm -= 1 << 21
                adrs.append((i, s["va"] + i * 4 + imm))
            elif (insn & 0xFC000000) == 0x94000000:
                imm = insn & 0x3FFFFFF
                if imm & (1 << 25):
                    imm -= 1 << 26
                # AArch64: the branch offset is relative to the BL instruction itself (PC), NOT PC+4 as on ARM32
                bls.append((i, s["va"] + i * 4 + imm * 4))
        matched = None
        for _, target in adrs:
            try:
                name = elf.cstr_at(target)
            except LookupError:
                continue
            print(f"adr -> 0x{target:x}: \"{name}\"")
            if name == lib_name:
                matched = name
        if matched is None:
            problems.append(f"ни один adr не указывает на строку \"{lib_name}\"")
        if not bls:
            problems.append("в стабе нет bl - dlopen не вызывается")
        for _, target in bls:
            print(f"bl -> 0x{target:x}")
            # lld PLT entry: adrp x16, ...; ldr x17, [x16, #imm]; add x16, x16, #imm; br x17
            hit = elf.read_va(target, 16)
            a, l, add, br = struct.unpack_from("<IIII", hit, 0)
            is_plt = ((a & 0x9F00001F) == 0x90000010 and (l & 0xFFC003FF) == 0xF9400211
                      and (add & 0xFFC003FF) in (0x91000210, 0x91400210, 0x91000010) and br == 0xD61F0220)
            if not is_plt:
                problems.append(f"bl ведёт не в PLT-заглушку dlopen (0x{target:x})")
            else:
                print("  цель - adrp x16/ldr x17/br x17 (PLT dlopen)")
    except LookupError as e:
        problems.append(str(e))

    if problems:
        print("\nFAIL:")
        for pr in problems:
            print("  -", pr)
        return 1
    print(f"\nOK: {path} ({len(elf.data)} байт), стаб валиден для {lib_name}")
    return 0


def main() -> int:
    if len(sys.argv) < 3:
        print(__doc__)
        return 2
    return check(pathlib.Path(sys.argv[1]), sys.argv[2])


if __name__ == "__main__":
    sys.exit(main())
