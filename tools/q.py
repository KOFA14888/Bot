"""Query helper over dump_out/index.json."""
import json
import pathlib
import re
import sys

ROOT = pathlib.Path(__file__).resolve().parent.parent
D = json.loads((ROOT / "dump_out" / "index.json").read_text(encoding="utf-8"))


def find(pat, asm=None, full=False):
    r = re.compile(pat, re.I)
    out = []
    for t in D:
        if asm and asm.lower() not in t["assembly"].lower():
            continue
        text = t["decl"]
        if r.search(text):
            out.append(t)
    return out


def show(t, methods=True):
    print("=" * 110)
    print(f"{t['assembly']} | {t['decl']} | flags={t['flags']} parent={t['parent']} typedef={t['typedef']}")
    print("  FIELDS:")
    for f in t["fields"]:
        print(f"    +0x{f['offset']:X} {f['kind']:8} {f['type']} {f['name']}  (tok {f['token']})")
    if methods:
        print("  METHODS:")
        for m in t["methods"]:
            print(f"    RVA 0x{m['rva']:X} tok={m['token']} flags={m['flags']} :: {m['signature']}")


if __name__ == "__main__":
    mode = sys.argv[1]
    if mode == "find":
        for t in find(sys.argv[2], sys.argv[3] if len(sys.argv) > 3 else None):
            print(f"{t['assembly']} :: {t['decl']} (f{len(t['fields'])} m{len(t['methods'])})")
    elif mode == "show":
        for t in find(sys.argv[2], sys.argv[3] if len(sys.argv) > 3 else None):
            show(t)
    elif mode == "search":
        # search methods/fields by name/signature
        r = re.compile(sys.argv[2], re.I)
        asm = sys.argv[3] if len(sys.argv) > 3 else None
        for t in D:
            if asm and asm.lower() not in t["assembly"].lower():
                continue
            for f in t["fields"]:
                if r.search(f["name"] + " " + f["type"]):
                    print(f"FIELD {t['assembly']} :: {t['decl']} :: +0x{f['offset']:X} {f['type']} {f['name']}")
            for m in t["methods"]:
                if r.search(m["signature"]):
                    print(f"METHOD {t['assembly']} :: {t['decl']} :: RVA 0x{m['rva']:X} {m['signature']}")
