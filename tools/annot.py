"""Disassemble libunity.so RVAs with BL targets annotated by method name from dump.cs.

Usage: python tools/annot.py 0xad89d3c 0x9d1a0b4 [--count N] [--grep text]
"""
import re
import sys

sys.path.insert(0, str(__import__("pathlib").Path(__file__).resolve().parent))
from asm import Elf

ROOT = __import__("pathlib").Path(__file__).resolve().parent.parent
_cache = None


def method_map():
    global _cache
    if _cache is not None:
        return _cache
    names = {}
    cls = "?"
    rx_cls = re.compile(r"^(?:public|internal|private|protected)?\s*(?:static\s+|sealed\s+|abstract\s+|readonly\s+)*(?:class|struct|interface)\s+([\w.<>`|+]+)")
    rx_rva = re.compile(r"RVA=0x([0-9a-f]+)")
    rx_name = re.compile(r"^\s*(?:[\w.\[\]<>, ]+?)\s+([\w.<>`|]+)\s*\(")
    with open(ROOT / "dump_out" / "dump.cs", encoding="utf-8", errors="replace") as f:
        for line in f:
            if line.startswith("// ") and "TypeDef=" in line:
                continue
            m = rx_cls.match(line.strip())
            if m and not line.startswith(" "):
                cls = m.group(1)
            if "RVA=0x" in line:
                r = rx_rva.search(line)
                if r and r.group(1) != "0":
                    nm = names.get(int(r.group(1), 16))
                    # the method name is on the next line
                    _pending.append((int(r.group(1), 16), cls, line))
    _cache = names
    return names


def build_names():
    names = {}
    cls = "?"
    rx_cls = re.compile(r"(?:class|struct|interface)\s+([\w.<>`|+]+)")
    rx_rva = re.compile(r"RVA=0x([0-9a-f]+)")
    rx_mname = re.compile(r"([\w.<>`|]+)\s*\(")
    pending = None
    with open(ROOT / "dump_out" / "dump.cs", encoding="utf-8", errors="replace") as f:
        for line in f:
            s = line.strip()
            if "RVA=0x" in s and "MethodDef=" in s:
                r = rx_rva.search(s)
                pending = (int(r.group(1), 16), cls) if r else None
                continue
            if pending is not None:
                if s.startswith("public ") or s.startswith("private ") or s.startswith("internal ") or s.startswith("protected "):
                    m = rx_mname.search(s)
                    if m:
                        names[pending[0]] = pending[1] + "::" + m.group(1)
                pending = None
                continue
            if (s.startswith("public ") or s.startswith("internal ") or s.startswith("private ") or s.startswith("protected ")) and (" class " in s or " struct " in s or s.startswith("public class") or s.startswith("public struct")):
                m = rx_cls.search(s)
                if m and " : " in s or (m and "{" not in s):
                    if m:
                        cls = m.group(1)
    _cache = names
    return names


def main():
    args = [a for a in sys.argv[1:] if not a.startswith("--")]
    count = 120
    for a in sys.argv[1:]:
        if a.startswith("--count="):
            count = int(a.split("=")[1])
    names = build_names()
    e = Elf()
    for a in args:
        rva = int(a, 0)
        print("=====", hex(rva))
        for addr, mn, op in e.disasm(rva, count):
            note = ""
            if mn in ("bl", "b") and op.startswith("#0x"):
                t = int(op[1:], 16)
                note = "   ; " + names.get(t, "?")
            print(f"  0x{addr:X}: {mn}\t{op}{note}")


if __name__ == "__main__":
    main()
