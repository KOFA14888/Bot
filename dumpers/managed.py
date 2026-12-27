
# ================================================================================
# TG Bot: t.me/imguisource_bot
# Main Channel (ImGui Source): t.me/ImGui_Source_FIXNEY
# Reserve Channel (shit src 🧨): t.me/il2cpp_src
# ================================================================================

"""Managed metadata shared by the two offline ELF readers."""

import json
import math
import re
import struct
from itertools import permutations


def one(label, candidates):
    items = list(candidates)
    if len(items) != 1:
        raise ValueError(f"{label}: expected one candidate, got {len(items)}")
    return items[0]


def literal_table(blob, words):
    # The index contains an extra boundary. Its start can be the highest
    # offset in the header, beyond the end inferred from the other sections.
    for n in words:
        if n < 2 or n - 1 not in words or n * 4 not in words:
            continue
        for p in words:
            if p < 380 or p % 4 or p + 4 * n > len(blob):
                continue
            if struct.unpack_from("<I", blob, p)[0]:
                continue
            length, = struct.unpack_from("<I", blob, p + 4 * (n - 1))
            if not length or length > len(blob):
                continue
            starts = [x for x in words if x >= 380 and x % 4 == 0
                      and x + ((length + 3) & ~3) in words
                      and (x + length <= p or x >= p + 4 * n)]
            if not starts:
                continue
            offsets = struct.unpack_from(f"<{n}I", blob, p)
            if all(x <= y for x, y in zip(offsets, offsets[1:])):
                for start in starts:
                    yield p, start, offsets


def write_literals(path, raw, start, offsets):
    with path.open("w", encoding="utf8", newline="\n") as output:
        output.write("[")
        for i, (x, y) in enumerate(zip(offsets, offsets[1:])):
            if not 0 <= start <= len(raw) or not 0 <= x <= y <= len(raw) - start:
                raise ValueError(f"Invalid literal #{i}")
            value = raw[start+x:start+y].decode("utf8")
            output.write(",\n" if i else "\n")
            output.write(json.dumps(dict(index=i, offset=start+x, length=y-x, value=value),
                                    ensure_ascii=False))
        output.write("\n]\n")


def open_generic(name):
    def parameters(match):
        arity = int(match[1])
        return "<" + "," * (arity - 1) + ">" if 1 <= arity <= 255 else match[0]
    return re.sub(r"`(\d+)(?=\+|$)", parameters, name)


def generic_name(name, args):
    """Distribute arguments over the declaring types of a nested type."""
    if not args:
        return name
    parts = name.split("+")
    arities = [int(m[1]) if (m := re.search(r"`(\d+)$", part)) else 0 for part in parts]
    if sum(arities) != len(args):
        return name + "<" + ", ".join(args) + ">"
    start = 0
    for i, n in enumerate(arities):
        if n:
            parts[i] = parts[i].rsplit("`", 1)[0] + "<" + ", ".join(args[start:start+n]) + ">"
            start += n
    return "+".join(parts)


def quote(value, char=False):
    text = json.dumps(value, ensure_ascii=True)[1:-1]
    if char:
        return "'" + text.replace("'", "\\'") + "'"
    return '"' + text + '"'


class Reader:
    """Bounded IL2CPP value stream. Compressed integers use big-endian prefixes."""

    def __init__(self, raw, start, end):
        if not 0 <= start <= end <= len(raw):
            raise ValueError("Invalid value range")
        self.data = memoryview(raw)[start:end]
        self.pos = 0

    def take(self, n):
        if not 0 <= n <= len(self.data) - self.pos:
            raise ValueError("Truncated value")
        self.pos += n
        return self.data[self.pos-n:self.pos]

    def number(self, fmt):
        return struct.unpack("<" + fmt, self.take(struct.calcsize("<" + fmt)))[0]

    def unsigned(self):
        v = self.number("B")
        if v < 128:
            return v
        if v < 192:
            return ((v & 63) << 8) | self.number("B")
        if v < 224:
            return ((v & 31) << 24) | int.from_bytes(self.take(3), "big")
        if v == 240:
            return self.number("I")
        if v in (254, 255):
            return 0xffffff00 | v
        raise ValueError(f"Bad compressed prefix {v:#x}")

    def signed(self):
        v = self.unsigned()
        return (v >> 1) ^ -(v & 1)

    def scalar(self, kind):
        if kind == 14:
            length = self.signed()
            return "null" if length == -1 else quote(bytes(self.take(length)).decode("utf8"))
        if kind == 8:
            return str(self.signed())
        if kind == 9:
            return str(self.unsigned()) + "U"
        formats = {2:"B", 3:"H", 4:"b", 5:"B", 6:"h", 7:"H", 10:"q", 11:"Q", 12:"f", 13:"d"}
        if kind not in formats:
            raise ValueError(f"Unsupported scalar kind {kind:#x}")
        v = self.number(formats[kind])
        if kind == 2:
            if v > 1:
                raise ValueError("Invalid Boolean")
            return "true" if v else "false"
        if kind == 3:
            return quote(chr(v), char=True)
        if kind in (12, 13):
            if not math.isfinite(v):
                name = "float" if kind == 12 else "double"
                return name + (".NaN" if math.isnan(v) else ".PositiveInfinity" if v > 0 else ".NegativeInfinity")
            if kind == 12:
                for digits in range(1, 10):
                    text = format(v, f".{digits}g")
                    try:
                        if struct.pack("<f", float(text)) == struct.pack("<f", v):
                            return text + "f"
                    except OverflowError:
                        continue
            return repr(v) + ("f" if kind == 12 else "d")
        return str(v) + {10:"L", 11:"UL"}.get(kind, "")


class Metadata:
    def __init__(self, raw, tables, string, type_count, kind, type_name, definition, fullname):
        self.raw, self.tables, self.string = raw, tables, string
        self.nt, self.kind, self.type_name = type_count, kind, type_name
        self.definition, self.fullname = definition, fullname
        self.words = set(struct.unpack_from("<95I", raw))
        self.offsets = sorted(p for p in self.words if 380 <= p < len(raw) and not p % 4)
        self.attributes = {}
        self.generics = {}
        self.constraints = {}
        self.counts = {}
        self.used_attributes = set()
        self.constructors = {}

    def integer(self, p, fmt="i"):
        return struct.unpack_from("<" + fmt, self.raw, p)[0]

    def get(self, table, index, field, fmt="i"):
        t = self.tables[table]
        if not 0 <= index < t["count"]:
            raise ValueError(f"Invalid {table} index {index}")
        return self.integer(t["offset"] + index * t["stride"] + t["fields"][field], fmt)

    def candidates(self, width):
        for n in self.words:
            if n > 0 and n * width in self.words:
                for p in self.offsets:
                    if p + n * width in self.words and p + n * width <= len(self.raw):
                        yield p, n

    def section(self, length):
        return one("byte section", (p for p in self.offsets
                   if p + ((length + 3) & ~3) in self.words and p + length <= len(self.raw)))

    def add(self, table, offset, stride, count, **fields):
        self.tables[table] = dict(offset=offset, stride=stride, count=count, fields=fields)

    def read_generics(self, params, count, name):
        def containers():
            for p, n in self.candidates(16):
                for arity, owner, start, method in permutations(range(0, 16, 4)):
                    cursor = 0
                    for i in range(n):
                        z = p + i*16
                        length = self.integer(z+arity)
                        flag = self.integer(z+method)
                        if (flag not in (0, 1) or self.integer(z+start) != cursor
                                or not 0 < length <= count-cursor
                                or not 0 <= self.integer(z+owner) < self.tables["methods" if flag else "types"]["count"]):
                            break
                        cursor += length
                    else:
                        if cursor == count:
                            yield p, n, arity, owner, start, method

        p, n, arity, owner, start, method = one("generic containers", containers())
        self.add("genericContainers", p, 16, n, arity=arity, owner=owner, start=start, method=method)
        items = [struct.unpack_from("<4i", self.raw, p+16*i) for i in range(n)]
        cols = [j for j in range(0, 14, 2) if not name <= j < name+4]
        values = {j: [self.integer(params+i*14+j, "H") for i in range(count)] for j in cols}
        owners = [i for i, r in enumerate(items) for _ in range(r[arity//4])]
        positions = [j for r in items for j in range(r[arity//4])]
        container = one("generic owner", (j for j in cols if values[j] == owners))
        pos = one("generic position", (j for j in cols if values[j] == positions))
        rest = set(cols) - {container, pos}

        def constraint_columns():
            for begin, size, flags in permutations(rest):
                cursor = 0
                for x, length in zip(values[begin], values[size]):
                    if length and x != cursor:
                        break
                    cursor += length
                else:
                    if cursor in self.words and cursor*4 in self.words:
                        yield begin, size, flags, cursor

        begin, size, flags, total = one("generic constraints", constraint_columns())
        constraints = self.section(4*total)
        self.add("genericParameters", params, 14, count, name=name, owner=container, position=pos,
                 flags=flags, constraintStart=begin, constraintCount=size)
        self.add("genericConstraints", constraints, 4, total, type=0)
        for r in items:
            is_method, index = bool(r[method//4]), r[owner//4]
            args, clauses = [], []
            for i in range(r[start//4], r[start//4] + r[arity//4]):
                arg = self.string(self.integer(params+i*14+name))
                f = values[flags][i]
                args.append({1:"out ", 2:"in "}.get(f & 3, "") + arg)
                bounds = ["struct"] if f & 8 else ["class"] if f & 4 else []
                for j in range(values[begin][i], values[begin][i]+values[size][i]):
                    bound = self.type_name(self.get("genericConstraints", j, "type"))
                    if bound != "System.ValueType" or not f & 8:
                        bounds.append(bound)
                if f & 16 and not f & 8:
                    bounds.append("new()")
                if bounds:
                    clauses.append("where " + arg + " : " + ", ".join(bounds))
            self.generics[is_method, index] = args
            self.constraints[is_method, index] = " ".join(clauses)
        self.counts["genericContainers"] = n

    def defaults(self, attrs):
        groups = {}
        for table, mask in (("fields", 0x8100), ("parameters", 0x1000)):
            expected = [i for i in range(self.tables[table]["count"])
                        if attrs(self.get(table, i, "type")) & mask]
            def find():
                for p, n in self.candidates(12):
                    if n != len(expected):
                        continue
                    for col in range(0, 12, 4):
                        if all(self.integer(p+i*12+col) == x for i, x in enumerate(expected)):
                            for typ, data in permutations({0, 4, 8} - {col}):
                                if all(0 <= self.integer(p+i*12+typ) < self.nt
                                       and self.integer(p+i*12+data) >= -1 for i in range(n)):
                                    yield p, col, typ, data
            p, col, typ, data = one(table+" defaults", find())
            self.add(table[:-1]+"Defaults", p, 12, len(expected), index=col, type=typ, data=data)
            groups[table] = [(self.integer(p+12*i+data), x, self.integer(p+12*i+typ))
                             for i, x in enumerate(expected)]
        starts = sorted({off for rows in groups.values() for off, _, _ in rows if off >= 0})
        # The byte count appears twice (size and element count), unlike table offsets.
        header = struct.unpack_from("<95I", self.raw)
        length = one("default data size", (n for n in self.words if n > starts[-1]
                     and header.count(n) >= 2 and any(p + ((n+3)&~3) in self.words for p in self.offsets)))
        blob = self.section(length)
        self.add("defaultData", blob, 1, length)
        ends = dict(zip(starts, starts[1:]+[length]))
        results = []
        for table, rows in groups.items():
            values = {}
            for offset, index, typ in rows:
                declared = self.get(table, index, "type")
                if table == "fields" and not attrs(declared) & 0x8000:
                    continue  # HasFieldRVA is an initializer, not a literal.
                if offset == -1:
                    name = self.type_name(declared)
                    literal = ("null" if self.kind(typ) in (14, 18, 28, 29, 15)
                               or name.startswith("System.Nullable<") else "default")
                else:
                    reader = Reader(self.raw, blob+offset, blob+ends[offset])
                    k = self.kind(typ)
                    if k == 21 and self.type_name(typ) == "System.Nullable<System.Boolean>":
                        k = 2
                    literal = reader.scalar(k)
                    # Initializers may be aligned, leaving zero padding after a literal.
                    if any(reader.data[reader.pos:]):
                        raise ValueError(f"Unexpected default size in {table} #{index}")
                    if table == "parameters" and self.kind(declared) == 17:
                        literal = f"({self.type_name(declared)}){literal}"
                values[index] = literal
            results.append(values)
            self.counts[table+"WithDefaults"] = len(values)
        self.fields, self.parameters = results

    def attr_type(self, reader):
        kind = reader.number("B")
        if kind == 0x55:
            index = reader.signed()
            owner = self.definition(index)
            field = self.get("types", owner, "fieldStart")
            return self.kind(self.get("fields", field, "type")), self.type_name(index)
        return kind, ""

    def attr_value(self, reader, spec=None, depth=0):
        if depth > 16:
            raise ValueError("Attribute nesting limit")
        k, enum = spec or self.attr_type(reader)
        if k in (0xff, 0x50):
            index = reader.signed()
            return "null" if index == -1 else "typeof(" + open_generic(self.type_name(index)) + ")"
        if k == 29:
            n = reader.signed()
            if n == -1:
                return "null"
            if not 0 <= n <= len(reader.data) - reader.pos:
                raise ValueError("Bad attribute array length")
            element = self.attr_type(reader)
            mixed = reader.number("B")
            names = {2:"bool", 3:"char", 4:"sbyte", 5:"byte", 6:"short", 7:"ushort",
                     8:"int", 9:"uint", 10:"long", 11:"ulong", 12:"float", 13:"double",
                     14:"string", 28:"object", 0xff:"System.Type", 0x50:"System.Type", 0x51:"object"}
            typ = element[1] or names.get(element[0], "object")
            values = [self.attr_value(reader, None if mixed else element, depth+1) for _ in range(n)]
            return "new " + typ + "[] { " + ", ".join(values) + " }"
        val = reader.scalar(k)
        return f"({enum}){val}" if enum else val

    def attribute_block(self, reader):
        count = reader.unsigned()
        if count > (len(reader.data)-reader.pos)//4:
            raise ValueError("Bad constructor count")
        methods = [reader.number("i") for _ in range(count)]
        for i in methods:
            if i not in self.constructors:
                if self.string(self.get("methods", i, "name")) != ".ctor":
                    raise ValueError(f"Invalid attribute constructor #{i}")
                self.constructors[i] = self.get("methods", i, "owner", "H")
        owners = [self.constructors[i] for i in methods]
        names = [self.fullname(i) for i in owners]
        result = []
        try:
            for owner, name in zip(owners, names):
                nargs, nf, np = (reader.unsigned() for _ in range(3))
                if nargs+nf+np > len(reader.data)-reader.pos:
                    raise ValueError("Bad attribute argument count")
                args = [self.attr_value(reader) for _ in range(nargs)]
                for members, label, n in (("fields", "field", nf), ("properties", "property", np)):
                    for _ in range(n):
                        value = self.attr_value(reader)
                        j = reader.signed()
                        target = owner
                        if j < 0:
                            j = -j-1
                            target = reader.unsigned()
                        if j >= self.get("types", target, label+"Count", "H"):
                            raise ValueError("Attribute member out of range")
                        index = self.get("types", target, label+"Start")+j
                        key = self.string(self.get(members, index, "name"))
                        args.append(key+" = "+value)
                result.append(name + ("(" + ", ".join(args) + ")" if args else ""))
            if reader.pos != len(reader.data):
                raise ValueError("Trailing attribute data")
        except ValueError as exc:
            self.counts["unparsedAttributeBlocks"] += 1
            if self.counts["unparsedAttributeBlocks"] <= 3:
                print("Attribute arguments:", exc, "constructors", methods, "position", reader.pos)
            return [name + " /* arguments unavailable */" for name in names]
        return result

    def read_attributes(self):
        def ranges():
            for p, n in self.candidates(8):
                for col in (0, 4):
                    end = p + (n-1)*8
                    if self.integer(end+col) == 0x20000000 and self.integer(p+4-col) == 0:
                        size = self.integer(end+4-col)
                        if size in self.words:
                            yield p, n, col, size

        p, n, token, length = one("custom attribute ranges", ranges())
        data = self.section(length)
        self.add("attributeRanges", p, 8, n, token=token, start=4-token)
        self.add("attributeData", data, 1, length)
        images = self.tables["images"]
        def columns():
            for size in range(0, 33, 2):
                lens = [self.integer(images["offset"]+i*36+size) for i in range(images["count"])]
                if min(lens) < 0 or sum(lens) != n-1:
                    continue
                for start in range(0, 33, 2):
                    cursor = 0
                    for i, count in enumerate(lens):
                        if count and self.integer(images["offset"]+i*36+start) != cursor:
                            break
                        cursor += count
                    else:
                        yield size, start, lens

        size, start, lens = one("image attribute columns", columns())
        images["fields"].update(attributeCount=size, attributeStart=start)
        self.counts.update(customAttributes=0, unparsedAttributeBlocks=0)
        cursor = 0
        for i, count in enumerate(lens):
            for j in range(cursor, cursor+count):
                key = (i, self.get("attributeRanges", j, "token"))
                left = self.get("attributeRanges", j, "start")
                right = self.get("attributeRanges", j+1, "start")
                if not 0 <= left < right <= length or key in self.attributes:
                    raise ValueError(f"Bad attribute range #{j}")
                block = self.attribute_block(Reader(self.raw, data+left, data+right))
                self.attributes[key] = block
                self.counts["customAttributes"] += len(block)
            cursor += count

    def annotation(self, image, token, target=""):
        key = (image, token)
        if key not in self.attributes:
            return ""
        self.used_attributes.add(key)
        return " ".join("[" + target + x + "]" for x in self.attributes[key])

    def infer_declarations(self):
        methods, types = self.tables["methods"], self.tables["types"]
        def column(table, test):
            return one("declaration column", (j for j in range(0, table["stride"]-3, 2)
                       if all(test(i, self.integer(table["offset"]+i*table["stride"]+j))
                              for i in range(table["count"]))))

        # A return parameter has its own ParamDef token, outside the argument list.
        methods["fields"]["returnToken"] = column(methods, lambda i, x: x >> 24 == 8)
        enums = set()
        self.nested = {}
        for i in range(types["count"]):
            outer = self.get("types", i, "declaring")
            if outer >= 0:
                owner = self.definition(outer)
                self.nested.setdefault(owner, []).append(dict(index=i, displayName=self.display(i)))
            start = self.get("types", i, "fieldStart")
            if start >= 0 and self.string(self.get("fields", start, "name")) == "value__":
                enums.add(i)
        # This metadata stores the integral type in the parent column of enums.
        # Check the IL2CPP enum flag against every value__ definition.
        types["fields"]["bitfield"] = column(types, lambda i, x: bool(x & 2) == (i in enums))
        self.counts["enums"] = len(enums)

    def type_kind(self, index):
        bits = self.get("types", index, "bitfield")
        if bits & 2:
            return "enum"
        if bits & 1:
            return "struct"
        return "interface" if self.get("types", index, "flags") & 32 else "class"

    def display(self, index, method=False):
        if method:
            name = self.string(self.get("methods", index, "name"))
        else:
            name = self.fullname(index)
        return generic_name(name, self.generics.get((method, index), []))

    def type_info(self, index):
        outer = self.get("types", index, "declaring")
        owner = self.definition(outer) if outer >= 0 else None
        return dict(displayName=self.display(index), constraints=self.constraints.get((False, index), ""),
                    namespace=self.string(self.get("types", index, "namespace")), declaringIndex=owner,
                    declaringType=self.display(owner) if owner is not None else "")
