
# ================================================================================
# Do not re-upload without credits:
# Bot: @imguisource_bot
# ImGui Source: @ImGui_Source_FIXNEY
# shit src 🧨: @il2cpp_src
# ================================================================================

"""Recover partial native layouts directly from ARM/AArch64 instruction operands."""
import json
from collections import Counter, defaultdict

CLASS = "Il2CppClass"
METHOD = "MethodInfo"
FIELD = "FieldInfo"
TYPE = "Il2CppType"
GETTERS = {
    "array_element_size": (CLASS, "element_size", "u32"),
    "assembly_get_image": ("Il2CppAssembly", "image", "Il2CppImage*"),
    "class_get_image": (CLASS, "image", "Il2CppImage*"),
    "class_get_name": (CLASS, "name", "const char*"),
    "class_get_namespace": (CLASS, "namespaze", "const char*"),
    "class_get_parent": (CLASS, "parent", "Il2CppClass*"),
    "class_get_declaring_type": (CLASS, "declaringType", "Il2CppClass*"),
    "class_get_element_class": (CLASS, "element_class", "Il2CppClass*"),
    "class_get_flags": (CLASS, "flags", "u32"),
    "class_get_rank": (CLASS, "rank", "u8"),
    "class_instance_size": (CLASS, "instance_size", "u32"),
    "field_get_type": (FIELD, "type", "const Il2CppType*"),
    "field_get_name": (FIELD, "name", "const char*"),
    "field_get_parent": (FIELD, "parent", "Il2CppClass*"),
    "field_get_offset": (FIELD, "offset", "i32"),
    "method_get_name": (METHOD, "name", "const char*"),
    "method_get_class": (METHOD, "klass", "Il2CppClass*"),
    "method_get_return_type": (METHOD, "return_type", "const Il2CppType*"),
    "method_get_param_count": (METHOD, "parameters_count", "u8"),
    "object_get_class": ("Il2CppObject", "klass", "Il2CppClass*"),
    "array_length": ("Il2CppArray", "max_length_low32", "u32"),
    "string_length": ("Il2CppString", "length", "i32"),
    "method_get_from_reflection": ("Il2CppReflectionMethod", "method", "const MethodInfo*"),
}
ITERATORS = {
    "class_get_fields": ("fields", "FieldInfo*", "field_count"),
    "class_get_methods": ("methods", "const MethodInfo**", "method_count"),
    "class_get_interfaces": ("implementedInterfaces", "Il2CppClass**", "interfaces_count"),
    "class_get_nested_types": ("nestedTypes", "Il2CppClass**", "nested_type_count"),
}


def load(x, arm, base, size, dest=None):
    """Unsigned immediate displacements only. An absent match is distinct from +0."""
    if arm:
        if x >> 16 & 15 != base or (dest is not None and x >> 12 & 15 != dest):
            return None
        if size == 2 and x & 0xFFF000F0 == 0xE1D000B0:
            return ((x >> 4) & 240) | (x & 15)
        if x & 0xFFF00000 == {1: 0xE5D00000, 4: 0xE5900000}.get(size):
            return x & 4095
    elif x >> 5 & 31 == base and (dest is None or x & 31 == dest):
        if x & 0xFFC00000 in {1: (0x39400000,), 2: (0x79400000,),
                              4: (0xB9400000, 0xB9800000), 8: (0xF9400000,)}[size]:
            return (x >> 10 & 4095) * size
    return None


def add(x, arm, base, dest):
    if arm and x >> 12 == 0xE2800 | base << 4 | dest:
        shift = (x >> 8 & 15) * 2
        return ((x & 255) << (32-shift) | (x & 255) >> shift) & 0xffffffff
    if not arm and x & 0xFFC003FF == 0x91000000 | base << 5 | dest:
        return x >> 10 & 4095
    return None


def bit_extract(x, arm, width):
    if width == 1 and x == (0xE2000001 if arm else 0x12000100):
        return 0
    if arm and x & 0xfff0f07f == 0xe7e00050 and (x >> 16 & 31) + 1 == width:
        return x >> 7 & 31
    if not arm and x & 0xffc003ff == 0x53000100:
        start = x >> 16 & 63
        if (x >> 10 & 63) + 1 - start == width:
            return start
    return None


def recover(out, digest, abi, rows, code, word, jump, target):
    arm = abi == "armeabi-v7a"
    ptr = 4 if arm else 8
    ret = 0xE12FFF1E if arm else 0xD65F03C0
    by_name = {r[0][7:]: r for r in rows}
    fields = defaultdict(list)
    sizes, notes, omitted = {}, [], []
    widths = {"u8": 1, "u16": 2, "u32": 4, "i32": 4, "uptr": ptr}

    def addr(key):
        return int(by_name[key][3], 16) if key in by_name else None

    def seq(p, count):
        if p is None or not all(code(p+4*i) for i in range(count)):
            return [0] * count
        return [word(p+4*i) for i in range(count)]

    def record(owner, name, typ, offset, source, p=None, bits=None):
        if offset is None or not 0 <= offset < 4096:
            omitted.append(owner + "." + name)
            return
        width = widths.get(typ, ptr if typ.endswith("*") else None)
        entry = dict(name=name, type=typ, offset=offset, width=width, source=source,
                     instruction_RVA=hex(p) if p is not None else None)
        if bits is not None:
            start, length = bits
            entry.update(bit=start, bits=length, mask=hex(((1 << length) - 1) << start))
        fields[owner].append(entry)

    def offset(owner, name):
        return next((x["offset"] for x in fields[owner] if x["name"] == name), None)

    def confirm(key, reason):
        if key in by_name and by_name[key][4] == "order":
            by_name[key][4:6] = ["code", reason]

    def internal(name, p, why):
        if code(p) and all(int(r[1], 16) != p and r[0] != "il2cpp_"+name for r in rows):
            location = f"0x{p:08X}"
            prefix = "".join(x.to_bytes(4, "little").hex() for x in seq(p, 2))
            rows.append(["il2cpp_"+name, location, "internal", location, "code", why, location, prefix])

    for key, (owner, name, typ) in GETTERS.items():
        p = addr(key)
        x, y = seq(p, 2)
        d = load(x, arm, 0, widths.get(typ, ptr), 0) if y == ret else None
        record(owner, name, typ, d, key, p)

    for key, owner, name, typ in [
        ("class_get_type", CLASS, "byval_arg", TYPE),
        ("string_chars", "Il2CppString", "first_char", "u16"),
    ]:
        p = addr(key)
        x, y = seq(p, 2)
        d = add(x, arm, 0, 0) if y == ret else None
        record(owner, name, typ, d, key, p)
        if d is not None:
            confirm(key, "returns address of embedded member")

    p = addr("class_get_assemblyname")
    a, b, c = seq(p, 3)
    reg = 0 if arm else 8
    if c == ret and load(a, arm, 0, ptr, reg) == offset(CLASS, "image") is not None:
        record("Il2CppImage", "name", "const char*", load(b, arm, reg, ptr, 0),
               "class_get_assemblyname via image", p+4)

    for key, (name, typ, count_name) in ITERATORS.items():
        p = addr(key)
        block = seq(p, 29)
        base = 6 if arm else 20
        # Both the initial and the continuation path must read the same pair.
        def repeated(width):
            hits = [(load(x, arm, base, width), i) for i, x in enumerate(block)]
            candidates = [d for d, n in Counter(d for d, _ in hits if d is not None).items() if n >= 2]
            if len(candidates) == 1:
                return candidates[0], p + 4*next(i for d, i in hits if d == candidates[0])
            return None, None

        table, tp = repeated(ptr)
        count, cp = repeated(2)
        if None in (table, count) or table == count:
            omitted.extend([CLASS+"."+name, CLASS+"."+count_name])
            continue
        record(CLASS, name, typ, table, key, tp)
        record(CLASS, count_name, "u16", count, key, cp)
        confirm(key, "iterator reads matching pointer and count on two paths")
        if name == "fields":
            strides = {add(x, arm, 0 if arm else 8, 0) for x in block}
            strides.discard(None)
            if len(strides) == 1 and 3*ptr+4 <= min(strides) <= 128 and min(strides) % ptr == 0:
                sizes[FIELD] = min(strides)

    p = addr("class_is_inflated")
    d = load(seq(p, 1)[0], arm, 0, ptr)
    if d is not None and d == load(seq(addr("class_get_nested_types"), 6)[5 if arm else 3], arm, 0, ptr):
        record(CLASS, "generic_class", "Il2CppGenericClass*", d, "class_is_inflated + nested type iterator", p)
        confirm("class_is_inflated", "same generic class pointer tested by nested type iterator")

    p = addr("method_is_instance")
    a = seq(p, 5)
    if (a[1:] == [0xe3a01001, 0xe2000010, 0xe0210220, ret] if arm else a[1:4] == [0x721c011f, 0x1a9f17e0, ret]):
        record(METHOD, "flags", "u16", load(a[0], arm, 0, 2, reg), "method_is_instance", p)
        confirm("method_is_instance", "tests static flag 0x10")

    for key, owner, name in [
        ("method_is_generic", METHOD, "is_generic"), ("method_is_inflated", METHOD, "is_inflated"),
        ("class_is_valuetype", CLASS, "valuetype"), ("class_is_generic", CLASS, "is_generic"),
        ("class_is_blittable", CLASS, "is_blittable"), ("class_is_enum", CLASS, "is_enum"),
    ]:
        p = addr(key)
        x, y, z = seq(p, 3)
        bit = bit_extract(y, arm, 1)
        d = load(x, arm, 0, 1, reg)
        if z == ret and d is not None and bit is not None and bit < 8:
            record(owner, name, "u8", d, key, p, (bit, 1))
            confirm(key, "returns a bit extracted from a byte")
        else:
            omitted.append(owner+"."+name)

    p = addr("method_get_param")
    a = seq(p, 7)
    count = load(a[0], arm, 0, 1, 3 if arm else 8)
    if count == offset(METHOD, "parameters_count") is not None:
        if arm and a[1:4] == [0xe1a02000, 0xe3a00000, 0xe1530001] and a[5:7] == [0x87900101, ret] and a[4] >> 28 == 8:
            record(METHOD, "parameters", "const Il2CppType**", load(a[4] | 0xe0000000, arm, 2, ptr, 0), "method_get_param", p+16)
        if not arm and a[1:3] == [0x6b01011f, 0x54000089] and a[4:6] == [0xf8615900, ret]:
            record(METHOD, "parameters", "const Il2CppType**", load(a[3], arm, 0, ptr, 8), "method_get_param", p+12)
        # The adjacent metadata lookup has a second bounds check and skips inflated methods.
        block = seq(p, 30)
        i, j, k, h = (10, 14, 21, 18) if arm else (8, 13, 19, 17)
        if (load(block[i], arm, 0, 1) == count
                and load(block[j], arm, 0, 1) == offset(METHOD, "is_inflated") is not None
                and load(block[k], arm, 0, ptr) == offset(METHOD, "klass") is not None
                and jump(p+4*(h-1), True) and jump(p+4*(k+3), True)):
            d = load(block[h], arm, 0, ptr)
            if d is not None:
                internal("method_get_param_name", p+(28 if arm else 32),
                         "bounds check, inflation test and per-index metadata lookup")
                record(METHOD, "metadataHandle", "void*", d, "method_get_param_name", p+4*h)

    # Accessors can use different starting bytes for the same bit range.
    for key, name, width in [("field_get_flags", "attrs", 16), ("type_get_type", "kind", 8)]:
        p = addr(key)
        a = seq(p, 4)
        base = 0
        if name == "attrs":
            if load(a[0], arm, 0, ptr, reg) != offset(FIELD, "type") or p is None:
                continue
            a, p, base = a[1:], p+4, reg
        for size in (1, 2, 4):
            direct = a[1] == ret and size * 8 == width
            d = load(a[0], arm, base, size, 0 if direct else reg)
            shift = 0 if direct else bit_extract(a[1], arm, width)
            if d is not None and shift is not None and shift+width <= size*8 and (direct or a[2] == ret):
                record(TYPE, name, "u"+str(size*8), d, key, p, (shift, width))
                confirm(key, "read and extract type descriptor bits")
                break

    for key, owner in [("method_has_attribute", METHOD), ("field_has_attribute", FIELD)]:
        p = addr(key)
        if p is None:
            continue
        calls = [jump(p+4*i, True) for i in range(8)]
        calls = [target(x) for x in calls if x]
        if not calls:
            continue
        x, y = seq(calls[0], 2)
        if y == ret and (d := load(x, arm, 0, 4, 0)) is not None:
            record(owner, "token", "u32", d, key+" token getter", calls[0])
            confirm(key, "loads declaring type and calls token getter")
            if owner == METHOD:
                internal("method_get_token", calls[0], "token getter called by attribute lookup")
            else:
                # Locate both storage paths by checking the parent and offset reads,
                # the -1 sentinel, and the branch destination for thread statics.
                start = calls[0]
                block = seq(start, 70)
                i, j, k, base, cls = (37, 65, 66, 5, 0) if arm else (26, 61, 63, 20, 8)
                if (load(block[i], arm, base, ptr, cls) == offset(FIELD, "parent") is not None
                        and load(block[j], arm, base, ptr, cls) == offset(FIELD, "parent")
                        and load(block[i+1], arm, base, 4) == offset(FIELD, "offset") is not None
                        and block[i-2] == (0xE3770001 if arm else 0x310006DF)
                        and block[i-1] == (0x0A000018 if arm else 0x54000440)):
                    record(CLASS, "static_fields", "void*", load(block[i+2], arm, cls, ptr),
                           "static storage via FieldInfo.parent", start+4*(i+2))
                    record(CLASS, "thread_static_fields_offset", "i32", load(block[k], arm, cls, 4),
                           "thread-static storage via FieldInfo.parent", start+4*k)

    p = addr("class_has_attribute")
    a = seq(p, 6)
    i = 4 if arm else 3
    if load(a[i-1], arm, 0, ptr) == offset(CLASS, "image") is not None:
        record(CLASS, "token", "u32", load(a[i], arm, 0, 4), "class_has_attribute", p+4*i)

    # Interface and ordinary virtual dispatch independently index by the same slot.
    p = addr("object_get_virtual_method")
    a = seq(p, 54)
    base, klass = (6, 12) if arm else (19, 8)
    slots = [(i, load(x, arm, base, 2)) for i, x in enumerate(a)]
    slots = [(i,d) for i,d in slots if d is not None]
    if (len(slots) == 2 and slots[0][1] == slots[1][1] and 12 <= slots[0][0] <= 20
            and slots[1][0] >= 44 and load(a[2], arm, 1, 2) == offset(METHOD, "flags") is not None):
        i, d = slots[0]
        record(METHOD, "slot", "u16", d, "object_get_virtual_method (two paths)", p+4*i)
        record(CLASS, "interface_offsets_count", "u16", load(a[i+1], arm, klass, 2),
               "object_get_virtual_method", p+4*(i+1))
        j = i + (4 if arm else 3)
        record(CLASS, "interfaceOffsets", "void*", load(a[j], arm, klass, ptr),
               "object_get_virtual_method", p+4*j)
        confirm("object_get_virtual_method", "two slot loads and method flags match")
        j = slots[1][0] + (3 if arm else 2)
        reg2 = 0 if arm else 8
        end = add(a[j], arm, reg2, reg2)
        if end is not None and end >= ptr and end-ptr in [add(x, arm, 0 if arm else klass, 0) for x in a]:
            record(CLASS, "vtable", "VirtualInvokeData[]", end-ptr, "object_get_virtual_method (two paths)", p+4*j)

    p = addr("runtime_invoke")
    if p is not None and load(seq(p, 11)[7 if arm else 9], arm, 7 if arm else 22, 2) == offset(METHOD, "flags") is not None:
        call = jump(p+(64 if arm else 76), True)
        helper = target(call) if call else None
        a = seq(helper, 70)
        matches = defaultdict(list)
        for i in range(9, len(a)):
            if (a[i] & 0xfffffff0 != 0xe12fff30 if arm else a[i] & 0xfffffc1f != 0xd63f0000):
                continue
            callee = a[i] & 15 if arm else a[i] >> 5 & 31
            base = 5 if arm else 20
            for j in range(i-9, i-1):
                u, v = (j, j+1) if arm else (j+1, j)
                first = load(a[u], arm, base, ptr, 0)
                indirect = load(a[v], arm, base, ptr, callee)
                if first is not None and indirect is not None and first != indirect:
                    matches[first, indirect].append((u,v))
        if len(matches) == 1 and len(next(iter(matches.values()))) >= 2:
            (first, indirect), sites = next(iter(matches.items()))
            for name, d, i in (("methodPointer", first, 0), ("invoker_method", indirect, 1)):
                record(METHOD, name, "void*", d, "runtime_invoke helper, repeated indirect calls", helper+4*sites[0][i])

    if (out/"layout.json").exists():
        meta = json.loads((out/"layout.json").read_text())
        if meta["sha256"] != digest:
            raise ValueError("Registration from a different ELF")
        for name in ("kind", "attrs"):
            d, shift = meta[name]
            for x in fields[TYPE]:
                if x["name"] == name and x["offset"]*8+x["bit"] != d*8+shift:
                    raise ValueError("Type descriptor conflict: "+name)
        record(TYPE, "data", "uptr", meta["typeData"], "layout.json typeData")
        d, bit = meta["byref"]
        record(TYPE, "byref", "u8", d + bit//8, "layout.json byref", bits=(bit%8,1))
        generic, inst, count = meta["generic"]
        record("Il2CppGenericClass", "type", "const Il2CppType*", generic, "layout.json generic")
        record("Il2CppGenericClass", "class_inst", "Il2CppGenericInst*", inst, "layout.json generic")
        record("Il2CppGenericInst", "type_argc", "u32", count, "layout.json generic")
        record("Il2CppGenericInst", "type_argv", "const Il2CppType**", ptr-count, "layout.json generic")
        element, rank = meta["array"]
        record("Il2CppArrayType", "etype", "const Il2CppType*", element, "layout.json array")
        record("Il2CppArrayType", "rank", "u8", rank, "layout.json array")

    for owner, expected in {
        METHOD: "parameters flags slot invoker_method methodPointer token metadataHandle",
        CLASS: "generic_class token static_fields thread_static_fields_offset vtable",
        TYPE: "kind attrs data byref",
    }.items():
        for name in expected.split():
            if offset(owner, name) is None:
                omitted.append(owner+"."+name)
    notes.append("Partial layouts. Bit masks use the indicated load width at the byte offset.")
    notes.append("Names inferred from API candidates. Static evidence does not establish ABI or runtime semantics.")
    return write_layouts(out, fields, sizes, ptr, abi, digest, omitted, notes)


def write_layouts(out, fields, sizes, ptr, abi, digest, omitted, notes):
    header = [
        "#pragma once",
        "#include <cstdint>",
        "",
        f"// {abi} SHA256 {digest}",
        "// Byte offsets from each structure base. Static analysis only.",
    ]
    result = {}
    for owner in sorted(fields):
        members = sorted(fields[owner], key=lambda f: (f["offset"], f.get("bit", -1)))
        if not members:
            continue
        header.extend(["", f"struct {owner} {{", "    using addr = std::uintptr_t;", ""])
        size = sizes.get(owner)
        if size is not None:
            header.append(f"    addr size = 0x{size:X};")
        cursor = 0
        for item in members:
            name, offset, width = item["name"], item["offset"], item["width"]
            header.append(f"    addr {name} = 0x{offset:X};")
            if "mask" in item:
                mask = int(item["mask"], 16)
                header.append(f"    addr {name}_mask = 0x{mask:X};")
                header.append(f'    addr {name}_shift = 0x{item["bit"]:X};')
            elif width:
                if offset < cursor or offset % width:
                    raise ValueError(f"Inconsistent native layout at {owner}.{name}")
                cursor = offset + width
        header.append("};")
        extent = max(f["offset"] + (f["width"] or 0) for f in members)
        if size is not None and size < extent:
            raise ValueError("Iterator stride smaller than member range")
        gaps = []
        classified = sorted((f["offset"], f["offset"]+f["width"]) for f in members if f["width"])
        start = 0
        for a, b in classified + [(size or extent, size or extent)]:
            if a > start:
                gaps.append(dict(offset=start, length=a-start))
            start = max(start, b)
        result[owner] = dict(size=size, known_extent=extent, gaps=gaps, fields=members)
    (out / "il2cpp-layouts.h").write_text("\n".join(header) + "\n", encoding="utf8")
    report = dict(sha256=digest, abi=abi, pointer_size=ptr, runtime_tested=False,
                  offsets="bytes from structure base; instruction_RVA relative to ELF",
                  structures=result, unresolved=sorted(set(omitted)), notes=notes)
    (out/"il2cpp-layouts.json").write_text(json.dumps(report, indent=2), encoding="utf8")
    return sum(len(s["fields"]) for s in result.values())
