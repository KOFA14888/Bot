"""Parse dump_out/dump.cs into a queryable JSON index (types, fields, methods, RVAs)."""
import json
import pathlib
import re
import sys

ROOT = pathlib.Path(__file__).resolve().parent.parent
SRC = ROOT / "dump_out" / "dump.cs"
DST = ROOT / "dump_out" / "index.json"

re_type = re.compile(r"^// (.+?)  TypeDef=(\d+)  typeIndex=(\d+)  token=(\S+)  flags=(\S+)  parent=(\S*)")
re_method = re.compile(
    r"^// MethodDef=(\d+) token=(\S+) flags=(\S+) slot=(\S+)(?: \([^)]*\))? RVA=(\S+) File=(\S+)"
)
re_field = re.compile(
    r"^\s*(.+?)\s+([\w<>`|\[\],.]+)\s+([\w<>`|\[\],.]+)\s*; // (instance|static) raw=(\S+) FieldDef=(\d+) token=(\S+) flags=(\S+)"
)


def main():
    types = []
    cur = None
    section = None
    pending_attrs = []
    pending_method = None
    with SRC.open("r", encoding="utf-8", errors="replace") as f:
        for line in f:
            line = line.rstrip("\n")
            if line.startswith("// ") and " TypeDef=" in line and "  typeIndex=" in line:
                m = re_type.match(line)
                if m:
                    cur = {
                        "assembly": m.group(1),
                        "typedef": int(m.group(2)),
                        "typeindex": int(m.group(3)),
                        "token": m.group(4),
                        "flags": m.group(5),
                        "parent": m.group(6),
                        "namespace": "",
                        "name": "",
                        "fields": [],
                        "methods": [],
                    }
                    section = None
                    pending_attrs = []
                    pending_method = None
                continue
            if cur is None:
                continue
            if line.startswith("// Namespace: "):
                cur["namespace"] = line[len("// Namespace: "):].strip()
                continue
            if line.startswith("// Layout: "):
                continue
            st = line.strip()
            if st == "// Fields":
                section = "fields"
                continue
            if st == "// Methods":
                section = "methods"
                continue
            if st == "// Properties":
                section = "properties"
                continue
            if st == "// Events":
                section = "events"
                continue
            if st == "// Nested types":
                section = "nested"
                continue
            if line.startswith("// ") and section is None and "fields=" in line:
                continue
            if line.startswith("// ") and ("MethodDef=" in line):
                m = re_method.match(line)
                if m and section == "methods":
                    pending_method = {
                        "methoddef": int(m.group(1)),
                        "token": m.group(2),
                        "flags": m.group(3),
                        "slot": m.group(4),
                        "rva": int(m.group(5), 0) if m.group(5) not in ("-",) else 0,
                    }
                    pending_attrs = []
                continue
            if line.startswith("// ") and "FieldDef=" in line and section == "fields":
                m = re_field.match(line)
                if m:
                    cur["fields"].append({
                        "attrs": m.group(1).strip(),
                        "type": m.group(2),
                        "name": m.group(3),
                        "kind": m.group(4),
                        "offset": int(m.group(5), 0),
                        "fielddef": int(m.group(6)),
                        "token": m.group(7),
                        "flags": m.group(8),
                    })
                continue
            if section == "fields" and line.startswith("    "):
                m = re_field.match(line)
                if m:
                    cur["fields"].append({
                        "attrs": m.group(1).strip(),
                        "type": m.group(2),
                        "name": m.group(3),
                        "kind": m.group(4),
                        "offset": int(m.group(5), 0),
                        "fielddef": int(m.group(6)),
                        "token": m.group(7),
                        "flags": m.group(8),
                    })
                continue
            if section == "methods":
                stl = line.strip()
                if stl.startswith("// MethodDef=") and "RVA=" in stl:
                    m = re_method.match(stl)
                    if m:
                        pending_method = {
                            "methoddef": int(m.group(1)),
                            "token": m.group(2),
                            "flags": m.group(3),
                            "slot": m.group(4),
                            "rva": int(m.group(5), 0) if m.group(5) not in ("-", "unknown") else 0,
                        }
                        pending_attrs = []
                    continue
                if line.startswith("    [") or (stl.startswith("// ") and pending_method is None):
                    pending_attrs.append(stl)
                    continue
                if line.startswith("    ") and stl.endswith(";") and pending_method is not None:
                    cur["methods"].append({
                        **pending_method,
                        "signature": stl,
                        "attrs": pending_attrs,
                    })
                    pending_method = None
                    pending_attrs = []
                    continue
                if line != "}":
                    continue
            if line.startswith("[") and section is None:
                pending_attrs.append(line.strip())
                continue
            if section is None and not line.startswith(" ") and not line.startswith("\t") and not line.startswith("//") and "{" not in line and line.strip() and not cur.get("name"):
                decl = line.strip()
                if ("class " in decl or "struct " in decl or "interface " in decl or "enum " in decl):
                    kind = "class"
                    for k in ("interface", "struct", "enum"):
                        if f" {k} " in decl:
                            kind = k
                    cur["kind"] = kind
                    cur["decl"] = decl
                    nm = decl.split(" : ")[0]
                    nm = nm.split("<")[0].strip()
                    cur["name"] = nm.split()[-1]
                continue
            if section is None and line.strip() == "{" and cur.get("name"):
                continue
            if line == "}" and cur is not None and cur.get("name") and section is not None:
                types.append(cur)
                cur = None
                section = None
                continue
            if line == "}" and cur is not None and cur.get("name"):
                types.append(cur)
                cur = None
                section = None
    out = [
        {k: v for k, v in t.items()}
        for t in types
        if t.get("name")
    ]
    DST.write_text(json.dumps(out, ensure_ascii=False), encoding="utf-8")
    print(f"indexed {len(out)} types -> {DST}")


if __name__ == "__main__":
    main()
