
# ================================================================================
# Source Distribution:
#   Bot:     https://t.me/imguisource_bot
#   Primary: https://t.me/ImGui_Source_FIXNEY (ImGui Source)
#   Second:  https://t.me/il2cpp_src (shit src 🧨)
# ================================================================================

"""Render each managed type while its members are available."""

import json

ACCESS = ("privatescope", "private", "private protected", "internal",
          "protected", "protected internal", "public", "unknown-access")
VISIBILITY = ("internal", "public", "public", "private", "protected",
              "internal", "private protected", "protected internal")


def modifiers(flags, method=False):
    words = [ACCESS[flags & 7]]
    if not method and flags & 64:
        words.append("const")
    else:
        if flags & 16:
            words.append("static")
        if not method and flags & 32:
            words.append("readonly")
        if method and flags & 0x400:
            words.append("abstract")
        elif method and flags & 0x40:
            if flags & 0x20 and not flags & 0x100:
                words.append("sealed")
            if not (flags & 0x20 and flags & 0x100):
                words.append("virtual" if flags & 0x100 else "override")
    return " ".join(words)


def declaration(row, interfaces, fields=()):
    flags = int(row["flags"], 16)
    parent = row["parent"]
    kind = "interface" if flags & 32 else {
        "System.Enum": "enum", "System.ValueType": "struct"
    }.get(parent, "class")
    if row["name"] == "System.Enum":
        kind = "class"
    kind = row.get("kind") or kind
    words = [VISIBILITY[flags & 7]]
    if kind == "class":
        if flags & 0x180 == 0x180:
            words.append("static")
        elif flags & 128:
            words.append("abstract")
        elif flags & 256:
            words.append("sealed")
    bases = ([parent] if parent and kind == "class" and "static" not in words else []) + [x["interfaceType"] for x in interfaces]
    if kind == "enum":
        bases = [f["type"] for f in fields if f["name"] == "value__"]
    name = row.get("displayName") or row["name"]
    constraints = row.get("constraints", "")
    return (" ".join(words + [kind, name]) + (" : " + ", ".join(bases) if bases else "")
            + (" " + constraints if constraints else ""))


def result_type(name):
    return "ref " + name[:-1] if name.endswith("&") else name


def parameter(row):
    typ = row["type"]
    if typ.endswith("&"):
        direction = int(row["attrs"], 16) & 3
        readonly = direction == 1 and "IsReadOnlyAttribute]" in row.get("attributes", "")
        typ = ("out " if direction == 2 else "in " if readonly else "ref ") + typ[:-1]
    annotation = row.get("attributes", "")
    text = (typ + " " + row["name"]).rstrip()
    if row.get("default"):
        text += " = " + row["default"]
    return (annotation + " " if annotation else "") + text


def field(row, declarations_only=False):
    flags = int(row["flags"], 16)
    value = " = " + row["value"] if row.get("value") else ""
    text = f'    {modifiers(flags)} {row["type"]} {row["name"]}{value};'
    if declarations_only:
        return text
    raw = row["offset"]
    if flags & 64:
        storage = "literal"
    elif not raw or int(raw, 16) < 0:
        storage = "static/special" if flags & 16 else "unknown"
    else:
        storage = "static" if flags & 16 else "instance"
    return (f'{text} // {storage} raw={raw or "unknown"} FieldDef={row["index"]}'
            f' token={row["token"]} flags={row["flags"]}')


def method_signature(owner, method, parameters, compact):
    args = ", ".join(map(parameter, parameters))
    prefix = modifiers(int(method["flags"], 16), True)
    name = method.get("displayName") or method["name"]
    if compact and name in (".ctor", ".cctor"):
        simple = owner.rsplit("+", 1)[-1].rsplit(".", 1)[-1].split("`", 1)[0]
        if name == ".cctor":
            prefix = "static"
        return f"    {prefix} {simple}({args}); // {name}"
    ret = result_type(method["returnType"])
    if ret.startswith("ref ") and "IsReadOnlyAttribute]" in method.get("returnAttributes", ""):
        ret = "ref readonly " + ret[4:]
    if compact and ret == "System.Void":
        ret = "void"
    constraints = method.get("constraints", "")
    suffix = " " + constraints if constraints else ""
    return f"    {prefix} {ret} {name}({args}){suffix};"


def accessor_text(methods, access):
    if not access:
        return "", ""
    flags = [(verb, int(methods[k]["flags"], 16)) for verb, k in access]
    best = max((f for _, f in flags), key=lambda f: f & 7)
    parts = []
    for verb, f in flags:
        visibility = f & 7
        modifier = ACCESS[visibility] + " " if visibility != (best & 7) else ""
        parts.append(f"{modifier}{verb};")
    return modifiers(best, True) + " ", " ".join(parts)


class Listing:
    def __init__(self, output, abi, digest, load, *, declarations_only=False):
        self.output = output
        self.abi = abi
        self.digest = digest
        self.load = load
        self.declarations_only = declarations_only
        self.counts = dict.fromkeys(("images", "types", "fields", "methods", "parameters",
                                     "properties", "events", "interfaces", "indexers"), 0)
        self.line(f"// libunity.so  {abi}  SHA256 {digest}")
        if declarations_only:
            self.line("// Managed metadata declarations. Method bodies are unavailable.")
        else:
            self.line("// Managed metadata listing. Field offsets are raw registration values.")
            self.line("// RVA is relative to the ELF base. File is a byte offset in the uncompressed ELF.")

    def line(self, text=""):
        print(text, file=self.output)

    def begin_image(self, attributes):
        self.counts["images"] += 1
        self.new_image = True
        self.image_attributes = attributes

    def write_manifest(self, directory, metadata_counts):
        manifest = dict(architecture=self.abi, sha256=self.digest, mode="declarations",
                        **self.counts, **metadata_counts)
        (directory / "manifest.json").write_text(json.dumps(manifest, indent=2), encoding="utf8")

    def write_type(self, row, data, sig, children=()):
        line = self.line
        counts = self.counts
        declarations_only = self.declarations_only
        index = row["index"]

        def annotations(member, indent="    "):
            if member.get("attributes"):
                line(indent + member["attributes"])
            if member.get("returnAttributes"):
                line(indent + member["returnAttributes"])

        methods = {m["index"]: m for m in data["methods"]}
        if (len(methods) != len(data["methods"]) or len(methods) != int(row["methods"])
                or len(data["fields"]) != int(row["fields"])):
            raise ValueError(f"Inconsistent owner {index}")
        counts["types"] += 1
        for name, rows in data.items():
            counts[name] += len(rows)
        line()
        if self.new_image:
            line(f'// Assembly: {row["image"]}')
            if self.image_attributes:
                line(self.image_attributes)
            self.new_image = False
        if not declarations_only:
            line(f'// {row["image"]}  TypeDef={index}  typeIndex={row["typeIndex"]}'
                 f'  token={row["token"]}  flags={row["flags"]}  parent={row["parent"] or "-"}')
            line("// " + "  ".join(f"{k}={len(v)}" for k, v in data.items()))
            if row.get("namespace"):
                line("// Namespace: " + row["namespace"])
            if row.get("declaringType"):
                line(f'// Declared in: {row["declaringType"]}  TypeDef={row["declaringIndex"]}')
            layout = {0:"Auto", 8:"Sequential", 16:"Explicit"}.get(int(row["flags"], 16) & 24)
            if layout:
                storage = [int(f["flags"], 16) for f in data["fields"]]
                constants = sum(bool(v & 64) for v in storage)
                static = sum(v & 80 == 16 for v in storage)
                instance = len(storage) - static - constants
                line(f'// Layout: {layout}  Nested types: {len(children)}'
                     f'  instance={instance}  static={static}  const={constants}')
        if int(row["flags"], 16) & 0x200:
            line("[System.Serializable]")
        counts["parameters"] += sum(map(len, sig.values()))
        if row["parent"] == "System.MulticastDelegate":
            invoke = [m for m in methods.values() if m["name"] == "Invoke"]
            if len(invoke) == 1:
                method = invoke[0]
                args = ", ".join(map(parameter, sig[method["index"]]))
                visibility = VISIBILITY[int(row["flags"], 16) & 7]
                name = row.get("displayName") or row["name"]
                bounds = row.get("constraints", "")
                line(f'// {visibility} delegate {result_type(method["returnType"])} '
                     f'{name}({args}){(" " + bounds) if bounds else ""};')
        annotations(row, "")
        line(declaration(row, data["interfaces"], data["fields"]))
        line("{")
        if children and not declarations_only:
            line("    // Nested types")
            for child in children:
                line(f'    // {child["displayName"]}  TypeDef={child["index"]}')
        if data["fields"]:
            enum = row.get("kind") == "enum" or row["parent"] == "System.Enum"
            line("    // Values" if enum else "    // Fields")
            for f in data["fields"]:
                if int(f["flags"], 16) & 0x80:
                    line("    [System.NonSerialized]")
                annotations(f)
                text = field(f, declarations_only)
                if enum and f["name"] == "value__":
                    if not declarations_only:
                        line("    // Underlying field: " + text.strip())
                elif enum and f.get("value") and int(f["flags"], 16) & 64:
                    note = "" if declarations_only else " // " + text.rsplit("; // ", 1)[-1]
                    line(f'    {f["name"]} = {f["value"]},{note}')
                else:
                    line(text)
        for category, actions in (("properties", ("get", "set")), ("events", ("add", "remove", "raise"))):
            if data[category]:
                line("    // " + category.title())
            for member in data[category]:
                keys = ("getterIndex", "setterIndex") if category == "properties" else ("addIndex", "removeIndex", "raiseIndex")
                access = [(verb, member[key]) for verb, key in zip(actions, keys) if member[key]]
                if any(k not in methods for _, k in access):
                    raise ValueError(f'{category} #{member["index"]}: accessor outside type {index}')
                prefix, info = accessor_text(methods, access)
                name = member["name"]
                note = ""
                if category == "properties":
                    get, set_ = member["getterIndex"], member["setterIndex"]
                    typ = methods[get]["returnType"] if get else sig[set_][-1]["type"] if set_ and sig[set_] else "?"
                    args = sig[get] if get else sig[set_][:-1] if set_ else []
                    suffix = "[" + ", ".join(map(parameter, args)) + "]" if args else ""
                    if args:
                        counts["indexers"] += 1
                        if name == "Item" and "static" not in prefix:
                            name, note = "this", " // Item"
                else:
                    typ, suffix = "event " + member["type"], ""
                if not declarations_only:
                    refs = " ".join(f"{verb} #{k};" for verb, k in access)
                    note += f' // index={member["index"]} token={member["token"]} {refs}'
                annotations(member)
                line(f'    {prefix}{result_type(typ)} {name}{suffix} {{ {info} }}{note}')
        if methods:
            line("    // Methods")
        for k, m in methods.items():
            signature = method_signature(row["name"], m, sig[k], declarations_only)
            if declarations_only:
                annotations(m)
                line(signature)
                continue
            addr = m["RVA"]
            pos = int(addr or "0", 16)
            if self.abi == "armeabi-v7a":
                pos &= ~1
            off = next((hex(o + pos - v) for _, flags, o, v, _, n, _, _ in self.load
                        if pos and flags & 1 and v <= pos < v+n), "-")
            slot = m["slot"] if m["slot"] != 65535 else "- (0xffff)"
            line(f'    // MethodDef={k} token={m["token"]} flags={m["flags"]}'
                 f' slot={slot} RVA={addr or "unknown"} File={off}')
            annotations(m)
            line(signature)
        line("}")
