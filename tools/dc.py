"""Print full dump.cs blocks for type declaration lines matching a regex.

Usage: python tools/dc.py <regex> [max_chars_per_type] [max_matches]
"""
import pathlib
import re
import sys

ROOT = pathlib.Path(__file__).resolve().parent.parent
TEXT = (ROOT / "dump_out" / "dump.cs").read_text(encoding="utf-8", errors="replace")
LINES = TEXT.splitlines()
# index of line starts for type declarations: a type declaration is followed eventually by '{'
DECL_RE = re.compile(r"^(?:\[.*\]\s*)?(?:public|internal|private|protected)\s+(?:static\s+|sealed\s+|abstract\s+|readonly\s+|unsafe\s+|ref\s+)*(?:class|struct|enum|interface)\s+\S+")


def blocks(regex, max_chars=8000, max_matches=20):
    r = re.compile(regex)
    starts = []
    for i, line in enumerate(LINES):
        if not line.startswith((" ", "\t", "/", "{", "}", "[")) and (" class " in line or " struct " in line or " enum " in line or " interface " in line) and not line.startswith("//"):
            starts.append(i)
    out = 0
    for idx, s in enumerate(starts):
        if not r.search(LINES[s]):
            continue
        # back up to comment block start
        b = s
        while b > 0 and LINES[b - 1].startswith("//"):
            b -= 1
        e = starts[idx + 1] if idx + 1 < len(starts) else len(LINES)
        blk = "\n".join(LINES[b:e]).rstrip()
        print("=" * 110)
        print(blk[:max_chars])
        if len(blk) > max_chars:
            print(f"... [truncated {len(blk) - max_chars} chars]")
        out += 1
        if out >= max_matches:
            break


if __name__ == "__main__":
    regex = sys.argv[1]
    max_chars = int(sys.argv[2]) if len(sys.argv) > 2 else 8000
    max_matches = int(sys.argv[3]) if len(sys.argv) > 3 else 20
    blocks(regex, max_chars, max_matches)
