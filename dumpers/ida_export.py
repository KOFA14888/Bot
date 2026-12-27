
# ================================================================================
# TG Project: @imguisource_bot
# Main: @ImGui_Source_FIXNEY - ImGui Source
# Additional: @il2cpp_src - shit src 🧨
# ================================================================================

"""Offline C declarations and Il2CppDumper-compatible IDA script data."""

import json
import re
import struct
from collections import Counter
from functools import lru_cache

from managed import generic_name


# IL2CPP element kinds. A zero width here denotes void, never an unknown size.
SCALARS = {
    1: ("void", 0), 2: ("unsigned char", 1), 3: ("unsigned short", 2),
    4: ("signed char", 1), 5: ("unsigned char", 1), 6: ("short", 2),
    7: ("unsigned short", 2), 8: ("int", 4), 9: ("unsigned int", 4),
    10: ("long long", 8), 11: ("unsigned long long", 8),
    12: ("float", 4), 13: ("double", 8),
}
NATIVE = {"u8": "unsigned char", "u16": "unsigned short", "u32": "unsigned int",
          "i32": "int", "uptr": "void *"}
KEYWORDS = set("""asm auto break case catch char class const continue default delete do double
else enum explicit extern false far float for friend goto if inline int interrupt long namespace
near new operator private protected public register return short signed sizeof static struct
switch template this throw true try typedef union unsigned using virtual void volatile while
restrict typeof bool alignas alignof constexpr nullptr static_assert thread_local""".split())


def ident(text, fallback):
    name = re.sub("[^A-Za-z0-9_]+", "_", text).strip("_")[:140] or fallback
    return "v_" + name if name[0].isdigit() or name in KEYWORDS else name


def unique_name(name, taken):
    value = name
    n = 1
    while value in taken:
        n += 1
        value = f"{name}_{n}"
    taken.add(value)
    return value


def type_sizes(blob, load, candidates, ptr, count, core):
    """Identify the instance-size column from Object and boxed primitive sizes."""
    fmt = "<I" if ptr == 4 else "<Q"
    ranges = [(v, v+n) for _, flags, _, v, _, n, _, _ in load if not flags & 1]

    def backed(address, length):
        return any(a <= address and address + length <= b for a, b in ranges)

    header = 2 * ptr
    known = [(core[name], header + size) for name, size in
             (("Object", 0), ("Byte", 1), ("Int32", 4), ("Int64", 8))]
    found = []
    for base in candidates:
        if not backed(base, count * ptr):
            continue
        sample = [(struct.unpack_from(fmt, blob, base + i*ptr)[0], size) for i, size in known]
        if not all(backed(p, 16) for p, _ in sample):
            continue
        for col in range(0, 16, 4):
            if not all(struct.unpack_from("<I", blob, p+col)[0] == size for p, size in sample):
                continue
            sizes = []
            for i in range(count):
                p, = struct.unpack_from(fmt, blob, base+i*ptr)
                if not backed(p, 16):
                    break
                size, = struct.unpack_from("<I", blob, p+col)
                if size > 0x7fffffff:
                    break
                sizes.append(size)
            else:
                found.append((sizes, dict(tableRVA=hex(base), instanceSizeColumn=col,
                                          boxedHeaderSize=header)))
    if len(found) != 1:
        return [None] * count, None
    return found[0]


def usage_slots(blob, load, ptr):
    """Read runs of encoded IL2CPP references in file-backed writable segments."""
    fmt = "<I" if ptr == 4 else "<Q"
    for _, flags, _, va, _, size, _, _ in load:
        if not flags & 2 or flags & 1:
            continue
        start = (va + ptr - 1) & -ptr
        end = (va + size) & -ptr
        run = []
        for i, (word,) in enumerate(struct.iter_unpack(fmt, memoryview(blob)[start:end])):
            tag = word >> 29
            if 1 <= tag <= 6 and word & 1:
                run.append((start + i*ptr, tag, (word & 0x1fffffff) >> 1))
            else:
                if len(run) >= 2:
                    yield from run
                run.clear()
        if len(run) >= 2:
            yield from run


def structure(name, members, size=None):
    """Emit packed, byte-positioned members. Overlapping alternatives share a union."""
    lines = [f"struct {name} {{"]
    cursor = 0
    taken = set()
    groups = {}
    for offset, width, typ, field in sorted(members, key=lambda x: x[0]):
        if offset < 0 or not width or (size is not None and offset+width > size):
            continue
        groups.setdefault(offset, []).append((width, typ, unique_name(field, taken)))
    for offset, group in groups.items():
        if offset < cursor:
            continue
        if offset > cursor:
            lines.append(f"    unsigned char _gap_{cursor:X}[{offset-cursor}];")
        if len(group) > 1:
            lines.append("    union {")
        for width, typ, field in group:
            prefix = "        " if len(group) > 1 else "    "
            lines.append(f"{prefix}{typ} {field};")
        if len(group) > 1:
            lines.append(f"    }} _at_{offset:X};")
        cursor = offset + max(v[0] for v in group)
    if size and cursor < size:
        lines.append(f"    unsigned char _gap_{cursor:X}[{size-cursor}];")
    if not cursor and not size:
        return ""
    return "\n".join(lines) + "\n};\n"


class IdaExport:
    def __init__(self, meta, ptr, sizes, generic_definition, attrs):
        self.meta, self.ptr, self.attrs = meta, ptr, attrs
        self.get = meta.get
        self.generic_definition = generic_definition
        self.offsets = [None] * meta.tables["fields"]["count"]
        self.methods = [None] * meta.tables["methods"]["count"]
        self.specs = None
        self.stats = Counter()
        self.names, self.kinds, self.sizes = [], [], []
        used = set()
        for i, raw_size in enumerate(sizes):
            kind = meta.type_kind(i)
            name = ident(meta.fullname(i), "Type") + "_o"
            self.names.append(unique_name(name, used))
            self.kinds.append(kind)
            adjust = 2*ptr if kind in ("struct", "enum") else 0
            self.sizes.append(raw_size-adjust if raw_size and raw_size > adjust else None)
        self.ctype = lru_cache(maxsize=meta.nt)(self._ctype)
        self.underlying = {}
        for i, kind in enumerate(self.kinds):
            if kind == "enum":
                field = self.get("types", i, "fieldStart")
                code = meta.kind(self.get("fields", field, "type"))
                if code in range(4, 12):
                    self.underlying[i] = SCALARS[code]

    def definition(self, index):
        k = self.meta.kind(index)
        if k == 21:
            owner = self.generic_definition(index)
        elif k in (15, 19, 20, 29, 30):
            return None
        else:
            owner = self.meta.definition(index)
        return owner if 0 <= owner < len(self.names) else None

    def _ctype(self, index):
        k = self.meta.kind(index)
        owner = self.definition(index)
        if k in SCALARS:
            text, width = SCALARS[k]
        elif k in (24, 25):
            text, width = ("" if k == 24 else "unsigned ") + ("long long" if self.ptr == 8 else "int"), self.ptr
        elif k in (20, 29):
            text, width = "Il2CppArray *", self.ptr
        elif owner is None:
            text, width = "void *", self.ptr
        elif owner in self.underlying:
            text, width = self.underlying[owner]
        elif self.kinds[owner] == "struct":
            text, width = self.names[owner], self.sizes[owner]
        else:
            text, width = self.names[owner] + " *", self.ptr
        if self.meta.type_name(index).endswith("&"):
            return text + "*", self.ptr
        return text, width

    def native_header(self, layouts):
        names = set(layouts) | {"Il2CppClass", "Il2CppObject", "Il2CppType", "Il2CppArray",
                                "Il2CppImage", "Il2CppGenericInst", "MethodInfo", "FieldInfo"}
        for name in sorted(names):
            yield f"typedef struct {name} {name};\n"
        for name, layout in layouts.items():
            members = []
            for field in layout["fields"]:
                typ = field["type"]
                if field["width"] and "mask" not in field:
                    members.append((field["offset"], field["width"], NATIVE.get(typ, typ), field["name"]))
            extent = layout["size"] or layout["known_extent"]
            if name == "Il2CppObject":
                extent = max(extent, 2 * self.ptr)
            yield structure(name, members, extent)

    def write_header(self, out, abi, digest):
        path = out / "il2cpp-layouts.json"
        layouts = {}
        if path.exists():
            data = json.loads(path.read_text(encoding="utf8"))
            if data["sha256"] != digest or data["pointer_size"] != self.ptr:
                raise ValueError("IDA layout build mismatch")
            layouts = data["structures"]
        with (out / "il2cpp.h").open("w", encoding="ascii", newline="\n") as file:
            file.write(f"// {abi} SHA256 {digest}\n")
            file.write("// Partial IL2CPP types for IDA. Unknown ranges are byte arrays.\n")
            file.write("#pragma pack(push, 1)\n")
            file.writelines(self.native_header(layouts))
            for name in self.names:
                file.write(f"typedef struct {name} {name};\n")
            completed, visiting = set(), set()

            def emit(i):
                if i in completed or i in visiting:
                    return
                visiting.add(i)
                kind, name, size = self.kinds[i], self.names[i], self.sizes[i]
                is_value = kind in ("struct", "enum")
                members, statics = [], []
                first = self.get("types", i, "fieldStart")
                count = self.get("types", i, "fieldCount", "H")
                for j in range(first, first + count):
                    offset = self.offsets[j]
                    t = self.get("fields", j, "type")
                    flags = self.attrs(t)
                    if flags & 64 or offset is None or offset < 0:
                        continue
                    static = flags & 16
                    if not static and is_value:
                        offset -= self.ptr*2
                    if offset < 0 or (not static and not size):
                        continue
                    typ, width = self.ctype(t)
                    if not width:
                        continue
                    if "*" not in typ and self.meta.kind(t) in (17, 21):
                        owner = self.definition(t)
                        if owner is not None and owner not in visiting:
                            emit(owner)
                        if owner not in completed and not (static and owner == i):
                            continue
                    field = ident(self.meta.string(self.get("fields", j, "name")), f"field_{j}")
                    (statics if static else members).append((offset, width, typ, field))
                if size and not is_value:
                    parent = self.get("types", i, "parent")
                    base = self.definition(parent) if parent >= 0 else None
                    limit = min((f[0] for f in members), default=size)
                    if base is not None and self.sizes[base] and self.sizes[base] <= limit and base not in visiting:
                        emit(base)
                        members.append((0, self.sizes[base], self.names[base], "base"))
                    elif limit >= self.ptr and "Il2CppObject" in layouts:
                        for f in layouts["Il2CppObject"]["fields"]:
                            if f["name"] == "klass" and f["offset"]+self.ptr <= limit:
                                members.append((f["offset"], self.ptr, "Il2CppClass *", "klass"))
                if size:
                    file.write(structure(name, members, size))
                    self.stats["definedTypes"] += 1
                else:
                    self.stats["opaqueTypes"] += 1
                if statics:
                    file.write(structure(name + "_StaticFields", statics))
                    self.stats["staticTypes"] += 1
                visiting.remove(i)
                completed.add(i)

            for i in range(len(self.names)):
                emit(i)
            file.write("#pragma pack(pop)\n")

    def type_code(self, index):
        if self.meta.type_name(index).endswith("&"):
            return "i"
        return {1:"v", 10:"j", 11:"j", 12:"f", 13:"d"}.get(self.meta.kind(index), "i")

    def specialization(self, spec):
        records, args, addresses, _ = self.specs
        cls, i, inst = records[spec*3:spec*3+3]
        return i, addresses.get(spec), (args[cls] if cls >= 0 else ()), (args[inst] if inst >= 0 else ())

    def method_name(self, i, cls=(), inst=()):
        owner = self.get("methods", i, "owner", "H")
        name = self.meta.display(owner)
        if cls:
            name = generic_name(self.meta.fullname(owner), [self.meta.type_name(t) for t in cls])
        method = self.meta.display(i, True)
        if inst:
            method = self.meta.string(self.get("methods", i, "name"))
            method = generic_name(method, [self.meta.type_name(t) for t in inst])
        return name + "$$" + method

    def parameter_type(self, t, cls, inst):
        kind = self.meta.kind(t)
        if kind in (19, 30):
            args = cls if kind == 19 else inst
            pos = self.get("genericParameters", self.meta.definition(t), "position", "H")
            if pos < len(args):
                text = self.ctype(args[pos])[0]
                if self.meta.type_name(t).endswith("&"):
                    return text + "*", "i"
                return text, self.type_code(args[pos])
        return self.ctype(t)[0], self.type_code(t)

    def entries(self):
        for i, address in enumerate(self.methods):
            yield i, address, (), ()
        if self.specs:
            for spec in self.specs[2]:
                yield self.specialization(spec)

    def script_methods(self):
        used = set()
        addresses = set()
        for i, address, cls, inst in self.entries():
            if not address:
                continue
            if address in addresses:
                self.stats["sharedMethodAddresses"] += 1
                continue
            addresses.add(address)
            owner = self.get("methods", i, "owner", "H")
            ret = self.get("methods", i, "returns")
            label = self.method_name(i, cls, inst)
            if label in used or len(label.encode("utf8")) > 460:
                label = label[:110] + f"_m{i}"
            name = unique_name(label, used)
            ret_type, ret_code = self.parameter_type(ret, cls, inst)
            args, codes = [], [ret_code]
            if not self.get("methods", i, "flags", "H") & 16:
                args.append(self.names[owner] + " *self")
                codes.append("i")
            first = self.get("methods", i, "paramStart")
            count = self.get("methods", i, "paramCount", "H")
            for j in range(first, first+count):
                t = self.get("parameters", j, "type")
                pname = self.meta.string(self.get("parameters", j, "name"))
                text, code = self.parameter_type(t, cls, inst)
                args.append(f"{text} arg{j-first}_{ident(pname, 'p')}")
                codes.append(code)
            args.append("const MethodInfo *method")
            codes.append("i")
            function = ident(label, "method") + f"_m{address:X}"
            signature = f"{ret_type} {function}({', '.join(args)});"
            yield dict(Address=address, Name=name, Signature=signature, TypeSignature="".join(codes))

    def field_refs(self):
        def candidates():
            for pos, count in self.meta.candidates(8):
                for swap in (False, True):
                    refs = []
                    for i in range(count):
                        x, y = struct.unpack_from("<ii", self.meta.raw, pos+8*i)
                        t, index = (y, x) if swap else (x, y)
                        if not 0 <= t < self.meta.nt or self.meta.kind(t) not in (17, 18, 21):
                            break
                        owner = self.definition(t)
                        if owner is None or not 0 <= index < self.get("types", owner, "fieldCount", "H"):
                            break
                        field = self.get("types", owner, "fieldStart") + index
                        refs.append((t, field))
                    else:
                        yield refs
        found = list(candidates())
        return found[0] if len(found) == 1 else []

    def usages(self, blob, load, literals):
        strings, metadata, methods = [], [], []
        fields = self.field_refs()
        for address, tag, index in usage_slots(blob, load, self.ptr):
            if tag == 5 and index < len(literals):
                strings.append(dict(Address=address, Value=literals[index]["value"]))
            elif tag in (1, 2) and index < self.meta.nt:
                desc = "Il2CppClass" if tag == 1 else "Il2CppType"
                text = self.meta.type_name(index)
                name = text + ("_TypeInfo" if tag == 1 else "_TypeVar")
                metadata.append(dict(Address=address, Name=name, Signature=f"{desc} *meta_{address:X};"))
            elif tag == 4 and index < len(fields):
                t, field = fields[index]
                label = self.meta.type_name(t) + "." + self.meta.string(self.get("fields", field, "name"))
                metadata.append(dict(Address=address, Name="Field$"+label, Signature=f"FieldInfo *field_{address:X};"))
            elif tag == 3 and index < len(self.methods):
                target = self.methods[index]
                label = "Method$" + self.method_name(index)
                if target:
                    methods.append(dict(Address=address, Name=label, MethodAddress=target))
                else:
                    metadata.append(dict(Address=address, Name=label, Signature=f"MethodInfo *method_{address:X};"))
            elif tag == 6 and self.specs and index < len(self.specs[0])//3:
                method, target, cls, inst = self.specialization(index)
                label = "Method$" + self.method_name(method, cls, inst)
                if target:
                    methods.append(dict(Address=address, Name=label, MethodAddress=target))
                else:
                    self.stats["methodSpecsWithoutCode"] += 1
                    metadata.append(dict(Address=address, Name=label, Signature=f"MethodInfo *method_{address:X};"))
            else:
                self.stats[f"skippedUsageTag{tag}"] += 1
        taken = set()
        for row in metadata + methods:
            label = row["Name"]
            if len(label.encode("utf8")) > 460 or label in taken:
                label = label[:110] + f'_{row["Address"]:X}'
            row["Name"] = unique_name(label, taken)
        return strings, metadata, methods

    def write(self, out, abi, digest, blob, load):
        self.write_header(out, abi, digest)
        literals = json.loads((out / "stringliterals.json").read_text(encoding="utf8"))
        strings, metadata, method_refs = self.usages(blob, load, literals)
        addresses = {a for a in self.methods if a}
        if self.specs:
            addresses.update(self.specs[2].values())
            self.stats["methodSpecs"] = self.specs[3]
        addresses = sorted(addresses)
        groups = [("ScriptMethod", self.script_methods()), ("ScriptString", strings),
                  ("ScriptMetadata", metadata), ("ScriptMetadataMethod", method_refs),
                  ("Addresses", addresses)]
        with (out / "script.json").open("w", encoding="utf8", newline="\n") as file:
            file.write("{")
            for n, (key, records) in enumerate(groups):
                if n:
                    file.write(",")
                file.write(f'\n"{key}": [')
                count = 0
                for record in records:
                    file.write(",\n" if count else "\n")
                    file.write(json.dumps(record, ensure_ascii=False, separators=(",", ":")))
                    count += 1
                self.stats[key] = count
                file.write("\n]")
            file.write("\n}\n")
        return dict(self.stats)


def read_specializations(meta, blob, load, ptr, near, type_table, arg_count, type_indices):
    """Validate the three linked registration tables as a unit, or leave them out."""
    fmt = "<I" if ptr == 4 else "<Q"
    data = [(v, v+n) for _, f, _, v, _, n, _, _ in load if not f & 1]
    code = [(v, v+n) for _, f, _, v, _, n, _, _ in load if f & 1]

    def backed(p, size):
        return p > 0 and any(lo <= p and p+size <= hi for lo, hi in data)

    def word(p):
        return struct.unpack_from(fmt, blob, p)[0]

    origins = [a for a in near if backed(a, ptr) and word(a) == type_table]
    if len(origins) != 1:
        return None
    # Pointers and counts are shuffled independently in this metadata profile.
    slots = [a for a in range(origins[0]-24*ptr, origins[0]+12*ptr, ptr) if backed(a, ptr)]
    tables = {word(a) for a in slots if backed(word(a), 16) and not word(a) % 4}
    counts = {struct.unpack_from("<I", blob, a+j)[0] for a in slots for j in range(0, ptr, 4)}

    # Function records immediately precede MethodSpec in the observed profile.
    # Check the spec column and the dense nonzero method pointer indices.
    candidates = []
    for start in tables:
        if struct.unpack_from("<ii", blob, start) != (0, 1):
            continue
        for specs in tables:
            count, tail = divmod(specs-start, 16)
            if tail or count < 2 or count not in counts or not backed(start, specs-start):
                continue
            pairs = memoryview(blob)[start:specs].cast("i")
            n = max(pairs[1::4])+1
            if n < 2 or n > count+1 or min(pairs[1::4]) < 0:
                continue
            nonzero = (j for j in pairs[1::4] if j)
            if not all(j == i for i, j in enumerate(nonzero, 1)):
                continue
            if n not in counts or not all(pairs[i-4] < pairs[i] for i in range(4, len(pairs), 4)):
                continue
            for entries in tables:
                if not backed(entries, n*ptr) or word(entries):
                    continue
                if all(any(lo <= (word(entries+j*ptr) & ~1) < hi for lo, hi in code)
                       for j in range(1, n)):
                    candidates.append((start, specs, entries, n, pairs))
    if len(candidates) != 1:
        return None
    start, specs, entries, n, pairs = candidates[0]
    # Only a registered size covering every referenced specialization is eligible.
    results = []
    for count in counts:
        if count <= pairs[-4] or not backed(specs, count*12):
            continue
        records = memoryview(blob)[specs:specs+12*count].cast("i")
        if not all(0 <= x < meta.tables["methods"]["count"] for x in records[1::3]):
            continue
        if min(records[0::3]) < -1 or min(records[2::3]) < -1:
            continue
        total = 1 + max(max(records[0::3]), max(records[2::3]))
        if total <= 0 or total not in counts:
            continue
        for table in tables:
            if not backed(table, ptr*total):
                continue
            args = []
            for i in range(total):
                p = word(table + i*ptr)
                if not backed(p, ptr*2):
                    break
                length, array = word(p+arg_count), word(p+ptr-arg_count)
                if not 0 < length < 256 or not backed(array, length*ptr):
                    break
                group = tuple(type_indices.get(word(array+j*ptr)) for j in range(length))
                if None in group:
                    break
                args.append(group)
            else:
                results.append((records, args, table))
    if len(results) != 1:
        return None
    records, args, table = results[0]
    for i in range(0, len(records), 3):
        cls, method, inst = records[i:i+3]
        owner = meta.get("methods", method, "owner", "H")
        if len(meta.generics.get((False, owner), ())) != (len(args[cls]) if cls >= 0 else 0):
            return None
        if inst >= 0 and len(meta.generics.get((True, method), ())) != len(args[inst]):
            return None
    addresses = {pairs[i]: word(entries + pairs[i+1]*ptr) & ~1
                 for i in range(0, len(pairs), 4) if pairs[i+1]}
    source = dict(functionsRVA=hex(start), specsRVA=hex(specs), pointersRVA=hex(entries),
                  argumentsRVA=hex(table), count=len(records)//3, pointers=n)
    return records, args, addresses, source
