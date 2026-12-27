"""Tiny ELF/ARM64 helper for static analysis of work/libunity.so (capstone)."""
import pathlib
import struct
import sys

from capstone import Cs, CS_ARCH_ARM64, CS_MODE_ARM

ROOT = pathlib.Path(__file__).resolve().parent.parent
LIB = ROOT / "work" / "libunity.so"


class Elf:
    def __init__(self, path=LIB):
        self.path = pathlib.Path(path)
        self.data = self.path.read_bytes()
        d = self.data
        assert d[:4] == b"\x7fELF" and d[4] == 2
        phoff = struct.unpack_from("<Q", d, 32)[0]
        phentsize, phnum = struct.unpack_from("<HH", d, 54)
        self.segs = []
        for i in range(phnum):
            p_type, p_flags, p_offset, p_vaddr, p_paddr, p_filesz, p_memsz, p_align = struct.unpack_from("<IIQQQQQQ", d, phoff + i * phentsize)
            if p_type == 1:
                self.segs.append((p_offset, p_vaddr, p_filesz, p_memsz, p_flags))

    def rva_to_off(self, rva):
        for off, va, fsz, msz, fl in self.segs:
            if va <= rva < va + fsz:
                return off + (rva - va)
        return None

    def read(self, rva, n):
        o = self.rva_to_off(rva)
        return self.data[o:o + n] if o is not None else None

    def disasm(self, rva, count=40):
        code = self.read(rva, count * 4 + 16)
        md = Cs(CS_ARCH_ARM64, CS_MODE_ARM)
        out = []
        for i, ins in enumerate(md.disasm(code, rva)):
            if i >= count:
                break
            out.append((ins.address, ins.mnemonic, ins.op_str))
        return out

    def print_disasm(self, rva, count=40):
        for addr, mn, op in self.disasm(rva, count):
            print(f"  0x{addr:X}: {mn}\t{op}")

    def code_ranges(self):
        return [(va, va + fsz) for off, va, fsz, msz, fl in self.segs if fl & 1]

    def find_calls_to(self, target, restrict=None, limit=50):
        """Find BL/B instructions reaching target RVA."""
        res = []
        ranges = restrict or self.code_ranges()
        data = self.data
        for lo, hi in ranges:
            o = self.rva_to_off(lo)
            if o is None:
                continue
            chunk = data[o:o + (hi - lo)]
            n = len(chunk) // 4
            words = struct.unpack_from("<%dI" % n, chunk)
            for i, w in enumerate(words):
                if (w & 0xFC000000) in (0x94000000, 0x14000000):  # BL / B
                    imm = w & 0x03FFFFFF
                    if imm & 0x02000000:
                        imm -= 0x04000000
                    tgt = lo + i * 4 + imm * 4
                    if tgt == target:
                        res.append(lo + i * 4)
                        if len(res) >= limit:
                            return res
        return res


def parse_hex_list(s):
    return [int(x, 0) for x in s.split(",") if x.strip()]


if __name__ == "__main__":
    e = Elf()
    if sys.argv[1] == "d":
        rva = int(sys.argv[2], 0)
        cnt = int(sys.argv[3]) if len(sys.argv) > 3 else 40
        e.print_disasm(rva, cnt)
    elif sys.argv[1] == "callers":
        tgt = int(sys.argv[2], 0)
        for c in e.find_calls_to(tgt):
            print(f"0x{c:X}")
    elif sys.argv[1] == "imports":  # find PLT-like stubs / imports by symbol name in dynsym
        pass
