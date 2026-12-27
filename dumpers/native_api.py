
# ================================================================================
# Telegram: @imguisource_bot | Join ImGui Source (t.me/ImGui_Source_FIXNEY) & shit src 🧨 (t.me/il2cpp_src)
# ================================================================================

"""Static recognition of a Unity IL2CPP wrapper family. No target code execution."""

import struct, re, json
from collections import Counter


def dynamic_exports(data, arm, load):
    """Read named function definitions when the ELF retains SHT_DYNSYM."""
    fmt = "<10I" if arm else "<II4QII2Q"
    shoff = struct.unpack_from("<I" if arm else "<Q", data, 32 if arm else 40)[0]
    step, count = struct.unpack_from("<HH", data, 46 if arm else 58)
    if not shoff or step != struct.calcsize(fmt) or shoff + count * step > len(data):
        return {}

    def section(i):
        return struct.unpack_from(fmt, data, shoff+i*step)

    entries = {}
    for i in range(count):
        _, kind, _, _, start, size, link, _, _, stride = section(i)
        if kind != 11 or link >= count or stride != (16 if arm else 24):
            continue
        strings = section(link)
        base, n = strings[4:6]
        if strings[1] != 3 or base+n > len(data) or start+size > len(data) or size % stride:
            continue
        if size // stride > 2000000:
            continue
        for pos in range(start, start+size, stride):
            if arm:
                key, addr, _, info, other, index = struct.unpack_from("<IIIBBH", data, pos)
            else:
                key, info, other, index, addr, _ = struct.unpack_from("<IBBHQQ", data, pos)
            if (not 0 < index < count or info not in (0x12, 0x22) or other & 3 not in (0, 3)
                    or key >= n or not data.startswith(b"il2cpp_", base+key)):
                continue
            end = data.find(b"\0", base+key, base+min(key+256,n))
            if end < 0 or not re.fullmatch(rb"il2cpp_[a-zA-Z0-9_]+", data[base+key:end]):
                continue
            if addr and addr % 4 == 0 and any(f & 1 and v <= addr and addr+4 <= v+z
                                              for _,f,_,v,_,z,_,_ in load):
                entries.setdefault(data[base+key:end].decode("ascii"), set()).add(addr)
    return {name: next(iter(values)) for name,values in entries.items() if len(values) == 1}


CALLER_TYPES = {"UnityEngine.Time", "UnityEngine.Application", "UnityEngine.Screen", "UnityEngine.SystemInfo"}


def write_api_header(out, abi, digest, rows):
    lines = [
        "#pragma once",
        "#include <cstdint>",
        "",
        f"// {abi} SHA256 {digest}",
        "// Entry RVAs relative to libunity.so. Static analysis only.",
        "using addr = std::uintptr_t;",
        "",
        "struct api {",
        "",
    ]
    for name, entry, *_ in rows:
        member = name.removeprefix("il2cpp_")
        lines.append(f"    addr {member} = 0x{int(entry, 16):X};")
    lines.append("};")
    (out / "api.h").write_text("\n".join(lines) + "\n", encoding="utf8")


def scan(b, arm, load, out, digest, exports=None, callers=()):
    abi = "armeabi-v7a" if arm else "arm64-v8a"
    ranges = [(v, v + n) for _, f, _, v, _, n, _, _ in load if f & 1]

    def code(p):
        return p > 0 and p % 4 == 0 and any(a <= p and p + 4 <= z for a, z in ranges)

    def word(p):
        return struct.unpack_from("<I", b, p)[0] if 0 <= p <= len(b)-4 else 0

    def jump(p, call=False):
        if not code(p):
            return 0
        x = word(p)
        k = 24 if arm else 26
        if x >> k != ((235 if call else 234) if arm else (37 if call else 5)):
            return 0
        sign = 1 << (k - 1)
        d = p + (8 if arm else 0) + 4 * (((x & (2 * sign - 1)) ^ sign) - sign)
        return d if code(d) else 0

    def follow(p):
        path = [p]
        while len(path) < 6:
            a = path[-1]
            d = jump(a)
            if (
                arm
                and code(a + 12)
                and word(a + 8) == 0xE08CC00F
                and word(a + 12) == 0xE12FFF1C
                and word(a) & 0xFFF0F000 == 0xE300C000
                and word(a + 4) & 0xFFF0F000 == 0xE340C000
            ):
                imm = lambda v: (v & 4095) | ((v >> 4) & 0xF000)
                d = (a + 16 + imm(word(a)) + (imm(word(a + 4)) << 16)) & 0xFFFFFFFF
            if not code(d) or d in path:
                break
            path.append(d)
        return path

    ret = 0xE12FFF1E if arm else 0xD65F03C0

    def simple(p):
        if not code(p) or not code(p + 4) or word(p + 4) != ret:
            return False
        x = word(p)
        return (
            (x & 0xFFFFF000 in [0xE5900000, 0xE5D00000])
            if arm
            else (x & 0xFFC003FF in [0xF9400000, 0xB9400000, 0xB9800000, 0x39400000])
        )

    def target(p):
        return follow(p)[-1]

    def cluster():
        # Find independent branch runs. Gaps vary even between adjacent releases.
        regex = rb"\xea{8,}" if arm else rb"[\x14-\x17]{8,}"
        for lo, hi in ranges:
            runs = [(lo + 4 * m.start(), len(m[0])) for m in re.finditer(regex, b[lo + 3 : hi : 4])]
            for i in range(len(runs) - 4):
                r = runs[i : i + 5]
                if [x[1] for x in r] != ([8, 10, 20, 18, 16] if arm else [8, 10, 20, 20, 21]):
                    continue
                s, c, f, m, z = [x[0] for x in r]
                if z - s > 2048 or s < 64 or not code(z + 96):
                    continue
                if not all(jump(p + 4 * k) for p, n in r for k in range(n)):
                    continue
                if word(s + 32) != (0xE3A01001 if arm else 0x52800021):
                    continue
                if not all(simple(target(c + j)) for j in (0, 20, 24, 28, 32, 36)):
                    continue
                if not all(simple(target(f + j)) for j in (4, 12, 16, 20)):
                    continue
                if len({target(c + j) for j in (0, 20, 24, 28, 32, 36)}) != 6:
                    continue
                if word(f - (188 if arm else 192)) != (0xE1A00001 if arm else 0xAA0103E0):
                    continue
                yield s, c, f, m, z

    found = list(cluster())
    rows = []
    missing = []

    def emit(name, entry, via=None, kind="wrapper", why="", guard=True):
        if not guard or not code(entry):
            missing.append(name)
            return
        path = [entry]
        if via is not None:
            dst = jump(via) or jump(via, True)
            if not dst:
                missing.append(name)
                return
            path.append(via)
            path += follow(dst)
        else:
            path = follow(entry)
        end = path[-1]
        if not why and simple(end):
            why = "single field load and return"
        if not why and len(path) == 1 and kind == "wrapper" and not word(entry):
            missing.append(name)
            return
        fmt = lambda x: f"0x{x:08X}"
        rows.append(
            [
                "il2cpp_" + name,
                fmt(entry),
                kind,
                fmt(end),
                "code" if why else "order",
                why or "wrapper sequence only",
                " > ".join(map(fmt, path)),
                b[entry : entry + 8].hex(),
            ]
        )

    def group(start, names):
        for j, name in enumerate(names.split()):
            p = start + 4 * j
            emit(name, p, guard=bool(jump(p)))

    if len(found) == 1:
        s, c, f, m, z = found[0]
        group(s - 44, "get_corlib add_internal_call free")
        group(s - 32, "array_class_get array_length array_new array_new_specific")
        group(s, "array_element_size assembly_get_image")
        group(s + 8, "class_enum_basetype class_from_system_type class_is_generic class_is_inflated class_is_subclass_of class_is_assignable_from")
        emit("class_from_type", s + 32, s + 36, why="sets argument 1 to one")
        p = s + 40
        if arm:
            ref = (p + 28 + word(p + 16 + (word(p + 8) & 4095))) & 0xFFFFFFFF
        else:
            x = word(p + 12)
            imm = ((x >> 5 & 0x7FFFF) << 2) | (x >> 29 & 3)
            ref = (
                ((p + 12) & ~4095)
                + (((imm ^ 0x100000) - 0x100000) << 12)
                + (word(p + 16) >> 10 & 4095)
            )
        emit(
            "class_from_name",
            p,
            p + 76,
            why="System.Reflection filter; success path",
            guard=b[ref : ref + 18] == b"System.Reflection\0",
        )
        group(
            c,
            "class_get_element_class class_get_fields class_get_nested_types class_get_field_from_name class_get_methods class_get_name class_get_namespace class_get_parent class_get_declaring_type class_instance_size",
        )
        emit("class_is_valuetype", c + 40, guard=word(c + 48) == ret)
        emit("class_is_blittable", c + 52, guard=word(c + 60) == ret)
        emit("class_get_flags", c + 64, guard=simple(c + 64))
        emit("class_is_abstract", c + 72, guard=word(c + 80) == ret)
        emit("class_is_interface", c + 84, guard=word(c + 84) & (0xFFFFF000 if arm else 0xFFC003FF) == (0xE5D02000 if arm else 0x39400008))
        domain = f - (192 if arm else 196)
        group(domain - 52, "class_value_size")
        emit("class_from_il2cpp_type", domain - 48, domain - 44,
             why="same type conversion target and argument as class_from_type",
             guard=word(domain-48) == word(s+32) and target(domain-44) == target(s+36))
        emit("class_get_type", domain - 40, guard=word(domain - 36) == ret)
        group(domain - 32, "class_has_attribute")
        emit("class_is_enum", domain - 28, guard=word(domain - 20) == ret)
        group(domain - 16, "class_get_image class_get_assemblyname")
        emit("class_get_rank", domain - 8, guard=simple(domain - 8))
        emit("domain_get", domain, guard=bool(jump(domain)))
        emit("domain_assembly_open", domain + 4, domain + 8, why="forwards name as first argument")
        group(
            f + 4,
            "field_get_name field_get_flags field_get_parent field_get_offset field_get_type field_get_value",
        )
        group(f + 28, "field_has_attribute")
        group(f + 60, "gc_get_used_size gc_get_heap_size")
        meth = m + (20 if arm else 28)
        group(meth, "method_get_return_type")
        group(meth + 4, "method_get_from_reflection method_get_object")
        group(
            meth + 12,
            "method_get_name method_is_generic method_is_inflated method_is_instance method_get_param_count method_get_param method_get_class",
        )
        group(meth + 40, "method_has_attribute object_get_class object_get_virtual_method")
        emit("object_new", meth + 52, meth + 56)
        group(z + (-20 if arm else 4), "object_unbox")
        if arm:
            emit("runtime_invoke_convert_args", z - 8, z)
        else:
            group(z + 16, "runtime_invoke_convert_args")
        group(z + (4 if arm else 20), "runtime_invoke runtime_object_init_exception runtime_unhandled_exception_policy_set")
        strings = z + (16 if arm else 32)
        group(strings, "string_length string_chars string_new")
        group(strings + 12, "string_new_wrapper")
        group(
            strings + 16, "string_new_len string_intern thread_current thread_attach thread_detach"
        )
        group(strings + (36 if arm else 40), "type_get_object type_get_type type_get_class_or_element_class")
        iface = target(c + 36) + 8
        emit(
            "class_get_interfaces",
            iface,
            kind="internal",
            guard=(
                word(iface) == word(target(c + 4))
                if arm
                else (word(iface) & 0xFF00001F) == 0xB4000001
            ),
        )
        method_iter = target(c + 16)
        proposals = []
        for a in range(method_iter + 32, method_iter + 512, 4):
            if arm:
                if word(a) == 0xE92D4800 and word(a + 8) == 0xE3A03000 and jump(a + 16, True):
                    proposals.append((a, a + 16))
            elif word(a) == 0x2A1F03E3 and word(a + 4) == 0xAA1F03E4 and jump(a + 8):
                proposals.append((a, a + 8))
        if len(proposals) == 1:
            a, j = proposals[0]
            impl = jump(j, arm)
            ok = any(jump(k, True) == method_iter for k in range(impl, impl + 180, 4))
            emit(
                "class_get_method_from_name",
                a,
                kind="internal",
                why="adapter calls method iterator through implementation",
                guard=ok,
            )
        else:
            missing.append("class_get_method_from_name")
        # Cross-check member relationships independently of wrapper order.
        byname = {r[0][7:]: r for r in rows}

        def impl(n):
            return int(byname[n][3], 16)

        def confirm(names, why):
            for name in names.split():
                if name in byname:
                    byname[name][4:6] = ["code", why]

        def links(x, y, n=16):
            if x not in byname or y not in byname:
                return False
            d = impl(x)
            return any(
                target(k) == impl(y)
                for i in range(d, d + n * 4, 4)
                if (k := jump(i, True) or jump(i))
            )

        if links("runtime_invoke_convert_args", "runtime_invoke", 170):
            confirm("runtime_invoke_convert_args runtime_invoke", "argument converter calls four-argument invoke")
        if links("class_from_system_type", "class_from_type", 6):
            confirm("class_from_system_type", "loads reflected type and calls type conversion")
        if links("string_new_wrapper", "string_new_len", 8):
            confirm("string_new_wrapper", "forwards to length overload")
        if links("array_new", "array_class_get") and links("array_new", "array_new_specific"):
            confirm(
                "array_new array_class_get array_new_specific",
                "array allocator calls class factory and specialized allocator",
            )
        if links("string_new", "string_new_len"):
            confirm("string_new string_new_len", "string factory forwards to length overload")
        if links("class_get_field_from_name", "field_get_name", 40):
            confirm("class_get_field_from_name field_get_name", "field lookup calls name getter")
        if links("class_get_field_from_name", "class_get_fields", 35):
            confirm("class_get_fields", "field lookup calls iterator")
        if "class_get_method_from_name" in byname:
            confirm("class_get_methods", "method lookup calls iterator")
        if "method_get_param_count" in byname and "method_get_param" in byname:
            x = word(impl("method_get_param_count"))
            y = word(impl("method_get_param"))
            if arm and (x & 4095) == (y & 4095) or not arm and (x & 0xFFFFFFE0) == (y & 0xFFFFFFE0):
                confirm(
                    "method_get_param_count method_get_param",
                    "matching count displacement in bounds check",
                )
        if "class_get_image" in byname and "class_get_assemblyname" in byname:
            im = impl("class_get_image")
            an = impl("class_get_assemblyname")
            if word(im) == (0xE5900000 if arm else 0xF9400000) and word(an + 8) == ret:
                confirm(
                    "class_get_image class_get_assemblyname",
                    "one versus two pointer loads from class",
                )
        if "domain_get" in byname and links("domain_get", "object_new", 30):
            confirm(
                "domain_get object_new", "domain singleton initialization calls object allocator"
            )

    # Independently identify the resolver used by generated Unity methods.
    refs = {}
    for a in callers:
        if not code(a):
            continue
        j = a + (32 if arm else 24)
        dst = jump(j, True)
        if dst and word(a + (52 if arm else 36)) == (0xE12FFF10 if arm else 0xD61F0000):
            refs[a] = target(dst)
    votes = Counter(refs.values()).most_common()
    if votes and votes[0][1] >= 4 and votes[0][1] * 4 >= 3 * len(refs):
        emit(
            "resolve_icall",
            votes[0][0],
            kind="internal",
            why=f"{votes[0][1]} generated Unity callers; may throw on failure",
        )
    else:
        missing.append("resolve_icall")
    if len(found) != 1:
        missing.append("no unique wrapper cluster")
    # Only the instruction family above is eligible for layout inference.
    # An exported symbol takes precedence over an inferred address.
    conflicts = []
    for name, entry in (exports or {}).items():
        for r in list(rows):
            if r[0] == name and int(r[1], 16) != entry:
                conflicts.append(dict(name=name, inferred=r[1], exported=hex(entry)))
                rows.remove(r)
    from layouts import recover
    layouts = recover(out, digest, abi, rows, code, word, jump, target)
    for name, entry in (exports or {}).items():
        rows[:] = [r for r in rows if r[0] != name]
        emit(name[7:], entry, kind="export", why="defined ELF dynamic function symbol")
        rows[-1][4] = "symbol"
        if name[7:] in missing:
            missing.remove(name[7:])
    columns = "name entry_RVA kind resolved_RVA evidence detail control_flow entry_bytes entry_file_offset resolved_file_offset".split()
    for row in rows:
        for column in (1, 3):
            p = int(row[column], 16)
            row.append(hex(next(o+p-v for _, flags, o, v, _, n, _, _ in load if flags & 1 and v <= p < v+n)))
    write_api_header(out, abi, digest, rows)
    status = dict(
        evidence=dict(Counter(r[4] for r in rows)),
        abi=abi,
        sha256=digest,
        cluster_count=len(found),
        entries=len(rows),
        conflicts=conflicts,
        layout_fields=layouts,
        runtime_tested=False,
        unresolved=missing,
        caller_votes=votes[:3],
    )
    (out / "api-status.json").write_text(json.dumps(status, indent=2))
    (out / "api.json").write_text(json.dumps(dict(**status, functions=[dict(zip(columns, r)) for r in rows]), indent=2))
    return status
