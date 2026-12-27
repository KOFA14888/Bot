
# ================================================================================
# +------------------------------------------------+
# | TG Bot: @imguisource_bot                       |
# | ImGui Source: @ImGui_Source_FIXNEY                        |
# | shit src 🧨: @il2cpp_src                        |
# +------------------------------------------------+
# ================================================================================

"""Offline ARM64 IL2CPP metadata reader. Python 3.10+, standard library."""

import argparse, hashlib, json, pathlib, re, struct, tempfile, sys
from functools import cache

from library_input import InputError, read_library
from listing import Listing
from ida_export import IdaExport, read_specializations, type_sizes
from managed import Metadata, generic_name, literal_table, one, write_literals
from native_api import CALLER_TYPES, dynamic_exports, scan

P = pathlib.Path


def explain_error(exc_type, error, trace):
    import traceback

    line = traceback.extract_tb(trace)[-1]
    print(
        f"Dump stopped in {line.name} (line {line.lineno}). {exc_type.__name__}: {error or line.line}",
        file=sys.stderr,
    )


sys.excepthook = explain_error
if not __debug__:
    sys.exit("Run without -O to enable all format checks.")
cli = argparse.ArgumentParser(description=__doc__)
cli.add_argument("source", type=P, help="ARM64 libunity.so or APK containing it")
cli.add_argument("-o", "--output", type=P, help="new directory for this dump")
mode = cli.add_mutually_exclusive_group()
mode.add_argument(
    "--api-only", action="store_true", help="scan wrappers without reading managed metadata"
)
mode.add_argument("--declarations-only", action="store_true", help="write only declarations and counts")
args = cli.parse_args()
declarations_only = args.declarations_only
src = args.source.resolve()
try:
    data, load, dyn, size = read_library(src, "arm64")
except InputError as exc:
    cli.error(str(exc))
digest = hashlib.sha256(data).hexdigest()
prefix = "declarations-" if declarations_only else "dump-"
dest = (args.output or src.with_name(prefix + digest[:12])).resolve()
if dest.exists():
    sys.exit(f"Already exists: {dest}. Choose a new folder with -o.")
print("SHA256", digest, flush=True)
# Rebuild the ELF virtual address space at base zero. Never load native code.
b = bytearray(size)


def read(p, fmt="Q"):
    if p < 0:
        raise ValueError("negative address")
    return struct.unpack_from("<" + fmt, b, p)[0]


def q(p):
    return read(p)


for _, flags, off, va, _, filesz, memsz, _ in load:
    b[va : va + filesz] = memoryview(data)[off : off + filesz]
exports = None if declarations_only else dynamic_exports(data, False, load)
del data
if args.api_only:
    dest.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(dir=dest.parent) as temp:
        stage = P(temp) / "result"
        stage.mkdir()
        status = scan(b, False, load, stage, digest, exports)
        stage.rename(dest)
    print("API only:", status)
    sys.exit(0 if status["entries"] else 2)


tags = dict(struct.iter_unpack("<QQ", memoryview(b)[dyn[3] : dyn[3] + dyn[5]]))
if 7 not in tags or tags.get(9, 24) != 24:
    sys.exit("Unsupported relocation format: expected ELF RELA")
for addr, info, add in struct.iter_unpack("<QQq", memoryview(b)[tags[7] : tags[7] + tags[8]]):
    if info & 0xFFFFFFFF == 1027:
        struct.pack_into("<Q", b, addr, add)


def matches(pattern):
    start = 0
    while (at := b.find(pattern, start)) >= 0:
        yield at
        start = at + 1


# No version numbers or sample hashes. All offsets in the inferred schema
# are relative to their records. Canonical offsets below belong to the writer.
from collections import Counter

profile = "inferred"


def unique(label, choices):
    options = set(choices)
    if len(options) != 1:
        raise ValueError(f"{label}: expected one candidate, got {len(options)} {list(options)[:5]}")
    return options.pop()


def detect():
    # All observed headers contain 95 unordered uint32s. Derive the base
    # from the pool's RVA minus its candidate relative offset.
    anchor = b"Bolt.Api\0\0\0\0\0Bolt.Api.dll\0"
    pools = list(matches(anchor))
    for marker in matches(struct.pack("<I", 380)):
        if marker < 380 or marker + 380 > size:
            continue
        w = struct.unpack_from("<189I", b, marker - 376)
        likely = [x for x in w if 10000 < x < 65536 and x * 82 in w]
        if not likely:
            continue
        for pool in pools:
            for off in w:
                p = pool - off
                if not marker - 376 <= p <= marker or p % 4:
                    continue
                vals = set(struct.unpack_from("<95I", b, p))
                if off in vals and all(
                    any(x > 100 and x * r in vals for x in vals) for r in [82, 32, 36, 14, 20, 24]
                ):
                    yield p, off


base, pool = unique("metadata header", detect())
vals = set(struct.unpack_from("<95I", b, base))
offsets = sorted(x for x in vals if 380 <= x < size - base and not x % 4)


def counts(w):
    return [x for x in vals if x > 100 and x * w in vals]


def number(w):
    return unique(f"{w}-byte table count", counts(w))


N = number(82)
M = number(32)
A = number(36)
if not 0 < N < 65536:
    raise ValueError("Unsupported type index width")
h = {16: pool, 144: N, 136: M, 108: A}


def H(o):
    return read(base + o, "H")


def I(o):
    return read(base + o, "i")


def u(o, n):
    return struct.unpack_from("<" + "i" * n, b, base + o)


def s(o):
    if not 0 <= o < string_size:
        raise ValueError(f"Bad string index {o}")
    p = base + pool + o
    return b[p : b.index(0, p, base + pool + string_size)].decode("utf8", "strict")


def token_table(w, tag):
    def candidates():
        for off in offsets:
            if base + off + 16 * w > size:
                continue
            for col in range(0, w - 3, 2):
                if all(I(off + col + i * w) >> 24 == tag for i in range(16)):
                    for n in counts(w):
                        if base + off + w * n > size:
                            continue
                        if all(I(off + col + i * w) >> 24 == tag for i in (n // 2, n - 1)) and (
                            base + off + w * n + w > size or I(off + col + n * w) >> 24 != tag
                        ):
                            yield off, col, n

    return unique(f"token {tag}", candidates())


tables = {}


def table(key, w, tag, name):
    off, col, n = token_table(w, tag)
    h[key] = off
    tables[name] = dict(offset=off, stride=w, count=n, token=col)
    return col, n


tt, _ = table(300, 82, 2, "types")
mt, _ = table(28, 32, 6, "methods")
ft, h[96] = table(32, 12, 4, "fields")
pt, h[312] = table(352, 12, 8, "parameters")
rt, R = table(164, 20, 23, "properties")
et, E = table(124, 24, 20, "events")
# Last section may be empty. Otherwise infer the end from the adjacent
# section boundary, or from the terminating string or attribute table.
end = max(offsets)
if end == pool:
    end = (
        b.index(b"__Il2CppFullySharedGenericStructType\0", base + pool)
        - base
        + len(b"__Il2CppFullySharedGenericStructType\0")
    )
    end = (end + 3) & ~3
elif I(end) == 0x02000002 and I(end + 8) == 0x02000003:
    end += 8 * unique(
        "attribute terminator",
        (n for n in counts(8) if I(end + 8 * n - 8) == 0x20000000 and I(end + 8 * n - 4) in vals),
    )
lit_index, lit_data, lit_offsets = one("literal index", literal_table(memoryview(b)[base:], vals))
end = max(end, lit_index + 4 * len(lit_offsets), lit_data + lit_offsets[-1])
if not any(v <= base and base+end <= v+length for _, _, _, v, _, length, _, _ in load):
    raise ValueError("Metadata extends outside file-backed segment")
h[52] = end
string_size = unique(
    "string bytes",
    (
        x
        for x in vals
        if x > 1000000
        and pool + ((x + 3) & ~3) in (set(offsets) | {end})
        and base + pool + x <= size
        and b[base + pool + x - 1] == 0
    ),
)
orig = bytes(b[base : base + end])


def pos(key, w, n, cond):
    return unique(str(key), (j for j in range(0, w - n + 1, 2) if cond(j)))


def at(key, w, j, i):
    return h[key] + i * w + j


def col(key, w, name, fn, pattern):
    return pos(
        name,
        w,
        2 if fn == H else 4,
        lambda j: all(fn(at(key, w, j, i)) == x for i, x in pattern.items()),
    )


def ti(i):
    return h[300] + 82 * i


def mi(i):
    return h[28] + 32 * i


def im(i):
    return h[276] + 36 * i


def strcol(key, w, label, patterns):
    def valid(j):
        for i, v in patterns.items():
            n = I(at(key, w, j, i))
            if (
                not 0 <= n < string_size
                or b[base + pool + n : base + pool + n + len(v) + 1] != v.encode() + b"\0"
            ):
                return False
        return True

    return pos(label, w, 4, valid)


tname = strcol(300, 82, "type name", {0: "<Module>", 1: "EmbeddedAttribute"})
ns = strcol(
    300, 82, "namespace", {1: "Microsoft.CodeAnalysis", 2: "System.Runtime.CompilerServices"}
)


def original_type_name(i):
    return s(I(ti(i) + tname))


def dll_candidate(o, j):
    for i in (0, 1, 2, A - 1):
        x = I(o + 36 * i + j)
        if not 0 <= x < string_size or not s(x).endswith((".dll", "__Generated")):
            return False
    return True


h[276], iname = unique(
    "images",
    (
        (o, j)
        for o in offsets
        if base + o + 36 * A <= size
        for j in range(0, 33, 2)
        if dll_candidate(o, j)
    ),
)

ic, ist = unique(
    "image type ranges",
    (
        (j, k)
        for j in range(0, 33, 2)
        if sum(I(im(i) + j) for i in range(A)) == N
        for k in range(0, 36, 2)
        if H(im(0) + k) == 0
        and all(H(im(i) + k) + I(im(i) + j) == H(im(i + 1) + k) for i in range(A - 1))
    ),
)


def spans(label, origin, stride, count, total):
    def pairs():
        for c in range(0, stride, 2):
            lens = memoryview(b)[base + origin + c : base + origin + stride * count].cast("H")[
                :: stride // 2
            ]
            if sum(lens) != total:
                continue
            for j in range(0, stride - 3, 2):
                seen = bytearray(total)
                for i, n in enumerate(lens):
                    start = I(origin + i * stride + j)
                    if not n:
                        if start != -1:
                            break
                    elif not 0 <= start <= total - n or any(seen[start : start + n]):
                        break
                    else:
                        seen[start : start + n] = bytes([1]) * n
                else:
                    yield j, c

    return unique(label, pairs())


ms0, mc0 = spans("methods", h[300], 82, N, M)
fs0, fc0 = spans("fields", h[300], 82, N, h[96])
rs, rc = spans("properties", h[300], 82, N, R)
es, ec = spans("events", h[300], 82, N, E)
ps0, pc0 = spans("parameters", h[28], 32, M, h[312])
print("Metadata tables found", hex(base), N, M, flush=True)


def backed(addr):
    return any(x[3] <= addr < x[3] + x[5] for x in load)


def executable(addr):
    return any(x[1] & 1 and x[3] <= addr < x[3] + x[5] for x in load)


def valid(x, n=8):
    return 4096 < x <= size - n


# Registration points to an array of types. The by-value entry for every
# definition points back to that definition's index before initialization.
near = set()
for p in matches(struct.pack("<I", N)):
    if any(x[1] & 2 and x[3] <= p < x[3] + x[5] for x in load):
        near.update(range((p & ~7) - 128, (p & ~7) + 136, 8))
ptrs = {q(j) for j in near if valid(j) and valid(q(j), N * 8) and q(j) % 8 == 0}


def type_arrays():
    for j in range(0, 79, 2):
        sample = [I(ti(i) + j) for i in (0, 1, 2, N // 2, N - 1)]
        if min(sample) < 0 or max(sample) > M * 4 or len(set(sample)) < 5:
            continue
        for p in ptrs:
            if not valid(p, 8 * (max(sample) + 1)):
                continue
            addrs = [q(p + 8 * x) for x in sample]
            if not all(valid(x, 24) for x in addrs):
                continue
            for d in (0, 8, 16):
                if [q(x + d) for x in addrs] == [0, 1, 2, N // 2, N - 1]:
                    yield j, p, d


tv, typetab, dataoff = unique("type table", type_arrays())


def field_arrays():
    for p in ptrs:
        for i in range(256):
            n = H(ti(i) + fc0)
            a = q(p + 8 * i)
            if not n and a:
                break
            if n and (
                not valid(a, n * 4)
                or not all(-1 <= read(a + 4 * k, "i") < 0x1000000 for k in range(n))
            ):
                break
        else:
            yield p


fieldtab = unique("field offsets", field_arrays())


def t(i):
    if i < 0 or not valid(typetab + 8 * i):
        raise ValueError("type index out of range")
    p = q(typetab + 8 * i)
    if not valid(p, 16):
        raise ValueError(f"invalid type entry {i}")
    return p


def datum(p):
    return q(p + dataoff)


def typeid(i):
    return I(ti(i) + tv)


def type_entry(i):
    return t(typeid(i))


nested = pos("declaring type", 82, 4, lambda j: I(ti(8) + j) == typeid(9) and I(ti(1) + j) == -1)
core = {
    original_type_name(i): i
    for i in range(N)
    if s(I(ti(i) + ns)) == "System" and I(ti(i) + nested) == -1
}


def named_index(x, name):
    return (
        0 <= x < 4 * M
        and valid(typetab + x * 8)
        and valid(q(typetab + x * 8), 24)
        and datum(q(typetab + x * 8)) == core[name]
    )


parent = pos(
    "base type",
    82,
    4,
    lambda j: I(ti(core["Object"]) + j) == -1
    and named_index(I(ti(core["Int32"]) + j), "ValueType")
    and named_index(I(ti(1) + j), "Attribute"),
)
flags = col(300, 82, "type attributes", I, {0: 0, 1: 0x100100, 2: 0x100100})
kinds = {"Void": 1, "Boolean": 2, "Byte": 5, "Int32": 8, "String": 14, "Object": 28}
kindoff, kindshift = unique(
    "IL2CPP type enum",
    (
        (d, r)
        for d in (0, 8, 16)
        if d != dataoff
        for r in range(25)
        if all((q(type_entry(core[name]) + d) >> r) & 255 == k for name, k in kinds.items())
    ),
)


def kind(p):
    return (q(p + kindoff) >> kindshift) & 255


def indices(label, key, w, excluded, check):
    return pos(label, w, 4, lambda j: all(abs(j - x) >= 4 for x in excluded) and check(j))


fname = strcol(32, 12, "field name", {0: "NullableFlags", 1: "Flag"})
fidx = indices("field type", 32, 12, [ft, fname], lambda j: True)
pname = strcol(352, 12, "parameter name", {0: "", 3: "code"})
pidx = indices("parameter type", 352, 12, [pt, pname], lambda j: True)
mname = strcol(28, 32, "method name", {0: ".ctor", 1: ".ctor", 7: "get_Descriptor"})
mowner = pos(
    "method owner",
    32,
    2,
    lambda j: all(H(mi(I(ti(i) + ms0)) + j) == i for i in range(250) if H(ti(i) + mc0)),
)
mflags = col(28, 32, "method flags", H, {0: 0x1886, 1: 0x1886, 7: 0x896})
mret = pos("return type", 32, 4, lambda j: all(named_index(I(mi(i) + j), "Void") for i in range(5)))


def members(i):
    start = I(ti(i) + ms0)
    return range(start, start + H(ti(i) + mc0))


def mn(i):
    return s(I(mi(i) + mname))


object_slots = {"ToString": 3, "GetHashCode": 2, "Finalize": 1}
slot = col(
    28,
    32,
    "virtual slot",
    H,
    {i: object_slots[mn(i)] for i in members(core["Object"]) if mn(i) in object_slots},
)
fieldptr = lambda i: t(I(h[32] + i * 12 + fidx))
attroff, attrshift = unique(
    "field attributes",
    (
        (d, k)
        for d in (0, 8, 16)
        if d != dataoff
        for k in range(32)
        if all((q(fieldptr(i) + d) >> k) & 65535 == x for i, x in enumerate([38, 38, 38, 17]))
    ),
)


def attrs(p):
    return (q(p + attroff) >> attrshift) & 65535


refs = []
plain = []
for i in members(core["Int32"]):
    start = I(mi(i) + ps0)
    for z in range(start, start + H(mi(i) + pc0)):
        p = t(I(h[352] + z * 12 + pidx))
        if kind(p) == 8:
            if mn(i) == "TryParse" and attrs(p) & 2:
                refs.append(p)
            elif not attrs(p):
                plain.append(p)
assert refs and plain
refOff, refBit = unique(
    "byref flag",
    (
        (d, k)
        for d in {attroff, kindoff}
        for k in range(32)
        if not (d == attroff and attrshift <= k < attrshift + 16)
        and all(q(p + d) & (1 << k) for p in refs)
        and not any(q(p + d) & (1 << k) for p in plain)
    ),
)
# Infer the upper bound from registration scalars and actual pointer runs.
largest = max(
    max(typeid(i) for i in range(N)),
    max(I(mi(i) + mret) for i in range(M)),
    max(I(h[32] + 12 * i + fidx) for i in range(h[96])),
)


def typeptr(p):
    return valid(p, 24) and kind(p) in (
        1,
        2,
        3,
        4,
        5,
        6,
        7,
        8,
        9,
        10,
        11,
        12,
        13,
        14,
        15,
        17,
        18,
        19,
        20,
        21,
        22,
        24,
        25,
        28,
        29,
        30,
    )


nsizes = sorted(
    {
        read(p + k, "I")
        for p in near
        for k in (0, 4)
        if valid(p) and largest < read(p + k, "I") < 4 * M
    }
)
nt = next(
    n
    for n in nsizes
    if valid(typetab, 8 * n) and all(typeptr(q(typetab + 8 * i)) for i in range(largest, n))
)
alltypes = {t(i) for i in range(nt)}


def samples(k):
    return [datum(x) for x in sorted(alltypes) if kind(x) == k][:48]


arr = samples(20)
gens = samples(21)
assert arr and gens
element = unique(
    "array element", (j for j in range(0, 40, 8) if all(q(a + j) in alltypes for a in arr))
)
rank = unique("rank", (j for j in range(0, 40, 8) if all(1 <= q(a + j) <= 32 for a in arr)))
generic = unique(
    "generic type", (j for j in range(0, 32, 8) if all(q(a + j) in alltypes for a in gens))
)


def gargs():
    for j in range(0, 32, 8):
        if j == generic:
            continue
        args = [q(a + j) for a in gens]
        if not all(valid(a, 16) for a in args):
            continue
        for count in [0, 8]:
            if all(
                1 <= q(a + count) < 256
                and valid(q(a + 8 - count))
                and q(q(a + 8 - count)) in alltypes
                for a in args
            ):
                yield j, count


inst, argcount = unique("generic arguments", gargs())
gsize = number(14)
h[292], gname = unique(
    "generic parameter names",
    (
        (o, j)
        for o in offsets
        if o + gsize * 14 <= end
        for j in range(0, 11, 2)
        if all(
            0 <= I(o + 14 * i + j) < string_size and s(I(o + 14 * i + j)) == v
            for i, v in enumerate(["T1", "T1", "T2"])
        )
    ),
)
print("Registration", hex(typetab), nt, hex(fieldtab), flush=True)


def iface_candidates():
    for n in counts(4):
        locations = [
            o
            for o in offsets
            if o + n * 4 in vals
            and o + 4 * n <= end
            and all(
                0 <= I(o + 4 * i) < nt and kind(t(I(o + 4 * i))) in (18, 21)
                for i in range(min(n, 50))
            )
        ]
        if not locations:
            continue
        try:
            st, c = spans("interface ranges", h[300], 82, N, n)
        except ValueError:
            continue
        for o in locations:
            yield o, st, c, n


h[40], ifs, ifc, niface = unique("interfaces", iface_candidates())
rname = strcol(164, 20, "property name", {0: "Descriptor", 1: "Parser"})
ename = strcol(124, 24, "event name", {0: "KeyGenerated"})


def access(key, w, st, c, excluded, verb, name):
    def check(j):
        hits = 0
        for i in range(N):
            for ix in range(I(ti(i) + st), I(ti(i) + st) + H(ti(i) + c)):
                o = h[key] + ix * w
                idx = I(o + j)
                if idx == -1:
                    continue
                if not 0 <= idx < H(ti(i) + mc0):
                    return False
                if idx > 0 and mn(I(ti(i) + ms0) + idx) == verb + "_" + s(I(o + name)):
                    hits += 1
                if hits == 10:
                    return True
        return False

    return indices(verb, key, w, excluded, check)


getter = access(164, 20, rs, rc, [rt, rname], "get", rname)
setter = access(164, 20, rs, rc, [rt, rname], "set", rname)
rflags = indices("property flags", 164, 20, [rt, rname, getter, setter], lambda j: True)
add = access(124, 24, es, ec, [et, ename], "add", ename)
remove = access(124, 24, es, ec, [et, ename], "remove", ename)
etype = indices(
    "event type",
    124,
    24,
    [et, ename, add, remove],
    lambda j: all(0 < I(h[124] + 24 * i + j) < nt for i in range(E)),
)
raiseoff = indices("event raise", 124, 24, [et, ename, add, remove, etype], lambda j: True)


# Normalize consumed columns in memory so the output writer is independent
# of the layout. The original binary and metadata.raw remain unchanged.
def normalize(label, key, w, n, columns):
    entry = tables.setdefault(label, dict(offset=h[key], stride=w, count=n))
    entry["fields"] = {name: src for name, (dst, src, width) in columns.items()}
    used = set()
    for dst, src, width in columns.values():
        if src < 0 or src + width > w or used.intersection(range(src, src + width)):
            raise ValueError("overlapping columns " + label)
        used.update(range(src, src + width))
    for i in range(n):
        o = h[key] + w * i
        for dst, src, width in columns.values():
            b[base + o + dst : base + o + dst + width] = orig[o + src : o + src + width]


normalize(
    "types",
    300,
    82,
    N,
    dict(
        eventStart=(0, es, 4),
        token=(4, tt, 4),
        parent=(8, parent, 4),
        fieldStart=(16, fs0, 4),
        methodCount=(20, mc0, 2),
        flags=(24, flags, 4),
        declaring=(28, nested, 4),
        byval=(32, tv, 4),
        propertyCount=(36, rc, 2),
        interfaceStart=(38, ifs, 4),
        namespace=(46, ns, 4),
        methodStart=(50, ms0, 4),
        interfaceCount=(54, ifc, 2),
        propertyStart=(58, rs, 4),
        name=(70, tname, 4),
        eventCount=(74, ec, 2),
        fieldCount=(80, fc0, 2),
    ),
)
normalize(
    "methods",
    28,
    32,
    M,
    dict(
        paramCount=(4, pc0, 2),
        returns=(6, mret, 4),
        token=(10, mt, 4),
        owner=(14, mowner, 2),
        slot=(16, slot, 2),
        paramStart=(18, ps0, 4),
        flags=(22, mflags, 2),
        name=(28, mname, 4),
    ),
)
normalize(
    "images", 276, 36, A, dict(typeCount=(8, ic, 4), name=(22, iname, 4), typeStart=(34, ist, 2))
)
normalize("fields", 32, 12, h[96], dict(token=(0, ft, 4), name=(4, fname, 4), type=(8, fidx, 4)))
normalize(
    "parameters", 352, 12, h[312], dict(name=(0, pname, 4), token=(4, pt, 4), type=(8, pidx, 4))
)
normalize(
    "properties",
    164,
    20,
    R,
    dict(
        flags=(0, rflags, 4),
        name=(4, rname, 4),
        setter=(8, setter, 4),
        token=(12, rt, 4),
        getter=(16, getter, 4),
    ),
)
normalize(
    "events",
    124,
    24,
    E,
    dict(
        add=(0, add, 4),
        name=(4, ename, 4),
        type=(8, etype, 4),
        raiseMethod=(12, raiseoff, 4),
        token=(16, et, 4),
        remove=(20, remove, 4),
    ),
)


def typ(i):
    return s(I(ti(i) + 70))


def img(i):
    return s(I(im(i) + 22))


def modmap():
    global ptr_off, count_off
    wanted = {
        img(i): sum(H(ti(j) + 20) for j in range(H(im(i) + 34), H(im(i) + 34) + I(im(i) + 8)))
        for i in range(A)
    }
    ptrs = {}
    for suffix in (b".dll\0", b"__Generated\0"):
        for at in matches(suffix):
            start = b.rfind(0, max(0, at - 512), at) + 1
            if at - start > 512:
                continue
            name = b[start : at + len(suffix) - 1].decode("utf8", "replace")
            if name in wanted:
                ptrs[start] = name
    candidates = []
    for _, fl, _, va, _, length, _, _ in load:
        if not fl & 2:
            continue
        for idx, (ptr,) in enumerate(
            struct.iter_unpack("<Q", memoryview(b)[va : va + length // 8 * 8])
        ):
            if ptr in ptrs:
                candidates.append((va + 8 * idx, ptrs[ptr]))

    def module(j):
        return {
            name: p for p, name in candidates if read(p + j, "I") == wanted[name] and wanted[name]
        }

    count_off = unique(
        "module method count",
        (j for j in range(-136, 137, 4) if len(module(j)) == sum(n > 0 for n in wanted.values())),
    )
    mods = module(count_off)

    def compatible(j):
        for name, pos in mods.items():
            n = wanted[name]
            a = q(pos + j)
            if not valid(a, n * 8):
                return False
            for i in (0, n // 2, n - 1):
                x = q(a + 8 * i)
                if x and not executable(x):
                    return False
        return True

    ptr_off = unique("module pointer array", (j for j in range(-136, 137, 8) if compatible(j)))
    return mods


def tn_impl(p):
    k = kind(p)
    x = datum(p)
    if k in (19, 30):
        v = s(I(h[292] + x * 14 + gname))
    elif k == 15:
        v = tn(x) + "*"
    elif k == 29:
        v = tn(x) + "[]"
    elif k == 20:
        v = tn(q(x + element)) + "[" + "," * (read(x + rank, "B") - 1) + "]"
    elif k == 21:
        a = q(x + inst)
        count = q(a + argcount)
        if not 1 <= count <= 255:
            raise ValueError("Invalid generic argument count")
        args = [tn(q(q(a + 8 - argcount) + 8 * j)) for j in range(count)]
        v = generic_name(tn(q(x + generic)), args)
    else:
        v = fullname(x)
    return v + ("&" if q(p + refOff) & (1 << refBit) else "")


tn = cache(tn_impl)

print("Metadata", hex(base), "types", h[144], "methods", h[136], flush=True)
dest.parent.mkdir(parents=True, exist_ok=True)
tmp = tempfile.TemporaryDirectory(dir=dest.parent)
out = P(tmp.name) / "result"
out.mkdir()
handles = []
import atexit

atexit.register(lambda: [f.close() for f in handles])


def output(name):
    f = open(out / name, "w", encoding="utf8", newline="")
    handles.append(f)
    return f


@cache
def fullname(i):
    if not 0 <= i < N:
        raise ValueError(f"Invalid definition index {i}")
    o = ti(i)
    ns = s(I(o + 46))
    parent = I(o + 28)
    return (fullname(datum(t(parent))) + "+" if parent >= 0 else (ns + "." if ns else "")) + typ(i)


def ty(i):
    return tn(checked_type(i))


def hx(x):
    return hex(x) if x != None else ""


def checked_type(index):
    if not 0 <= index < nt:
        raise ValueError(f"Invalid type reference {index}")
    return t(index)


details = Metadata(orig, tables, s, nt, lambda i: kind(checked_type(i)), ty,
                   lambda i: datum(checked_type(i)), fullname)
details.add("literalOffsets", lit_index, 4, len(lit_offsets))
details.add("literalData", lit_data, 1, lit_offsets[-1])
details.counts["stringLiterals"] = len(lit_offsets)-1
details.read_generics(h[292], gsize, gname)
details.defaults(lambda i: attrs(checked_type(i)))
details.read_attributes()
details.infer_declarations()
print("Managed metadata", details.counts, flush=True)

mods = {} if declarations_only else modmap()
listing = Listing(output("dump.cs"), "arm64-v8a", digest, load, declarations_only=declarations_only)
callers = []
if not declarations_only:
    sizes, size_source = type_sizes(b, load, ptrs, 8, N, core)
    ida = IdaExport(details, 8, sizes,
                    lambda i: datum(q(datum(checked_type(i)) + generic)),
                    lambda i: attrs(checked_type(i)))
    ida.specs = read_specializations(details, b, load, 8, near, typetab, argcount,
                                     {t(i): i for i in range(nt)})
    dump = output("dump.basic.cs")
    print(
        "// Standoff 2 ARM64 | SHA256 "
        + digest
        + " | metadata listing only | RVA relative to libunity.so",
        file=dump,
    )
    (out / "metadata.raw").write_bytes(orig)
    write_literals(out / "stringliterals.json", orig, lit_data, lit_offsets)
seen = set()
ms = set()
fs = set()
ps = set()
nrv = 0
nf = 0
missing = 0
for a in range(h[108]):
    name = img(a)
    start = H(im(a) + 34)
    cnt = I(im(a) + 8)
    mod = mods.get(name)
    total = sum(H(ti(j) + 20) for j in range(start, start + cnt))
    listing.begin_image(details.annotation(a, 0x20000001, "assembly: "))
    if total and not mod and not declarations_only:
        raise ValueError("Missing code module " + name)
    for i in range(start, start + cnt):
        o = ti(i)
        f0 = I(o + 16)
        fc = H(o + 80)
        m0 = I(o + 50)
        mc = H(o + 20)
        parent = I(o + 8)
        nm = fullname(i)
        par = ty(parent) if parent >= 0 else ""
        category = details.type_kind(i)
        underlying = ""
        if category == "enum":
            underlying, par = ty(I(h[32] + f0 * 12 + 8)), "System.Enum"
        assert i not in seen and datum(t(I(o + 32))) == i
        seen.add(i)
        row = dict(index=i, image=name, name=nm, token=hx(I(o + 4)), typeIndex=I(o + 32),
                   flags=hx(I(o + 24)), parent=par, fields=fc, methods=mc, kind=category,
                   attributes=details.annotation(a, I(o + 4)), **details.type_info(i))
        members_data = dict(fields=[], properties=[], events=[], methods=[], interfaces=[])
        signatures = {}
        if not declarations_only:
            print(
                f"\n// {name} | TypeDef {i} | {I(o+4):#010x}\n"
                + category + " "
                + details.display(i)
                + (" : " + (underlying or par) if par else "")
                + "\n{",
                file=dump,
            )
        fo = 0 if declarations_only else q(fieldtab + i * 8)
        for j in range(fc):
            idx = f0 + j
            token, n, typidx = u(h[32] + idx * 12, 3)
            assert token >> 24 == 4 and idx not in fs
            fs.add(idx)
            fl = attrs(t(typidx))
            off = read(fo + 4 * j, "i") if fo else None
            nf += off != None
            value = details.fields.get(idx, "")
            members_data["fields"].append(dict(
                index=idx, token=hx(token), offset=hx(off), name=s(n), type=ty(typidx),
                flags=hx(fl), value=value, attributes=details.annotation(a, token)))
            if not declarations_only:
                ida.offsets[idx] = off
                print(
                    "    "
                    + ("const " if fl & 64 else "static " if fl & 16 else "")
                    + ty(typidx)
                    + " "
                    + s(n)
                    + (" = " + value if value else "")
                    + "; // "
                    + (hx(off) or "no offset table"),
                    file=dump,
                )

        def acc(v):
            assert v == -1 or 0 <= v < mc, (i, v, mc)
            return str(m0 + v) if v >= 0 else ""

        for j in range(H(o + 36)):
            ix = I(o + 58) + j
            flags, n, setter, token, getter = u(h[164] + 20 * ix, 5)
            assert token >> 24 == 23
            members_data["properties"].append(dict(
                index=ix, token=hx(token), name=s(n), getterIndex=acc(getter),
                setterIndex=acc(setter), attributes=details.annotation(a, token)))
        for j in range(H(o + 74)):
            ix = I(o) + j
            add, n, et, raise_, token, remove = u(h[124] + 24 * ix, 6)
            assert token >> 24 == 20
            members_data["events"].append(dict(
                index=ix, token=hx(token), name=s(n), type=ty(et), addIndex=acc(add),
                removeIndex=acc(remove), raiseIndex=acc(raise_), attributes=details.annotation(a, token)))
        for j in range(H(o + 54)):
            members_data["interfaces"].append(dict(interfaceType=ty(I(h[40] + 4 * (I(o + 38) + j)))))
        for j in range(mc):
            idx = m0 + j
            z = h[28] + idx * 32
            token = I(z + 10)
            n = s(I(z + 28))
            ret = ty(I(z + 6))
            pc = H(z + 4)
            p0 = I(z + 18)
            fl = H(z + 22)
            assert (
                H(z + 14) == i
                and token >> 24 == 6
                and idx not in ms
                and 1 <= token & 0xFFFFFF <= total
            )
            ms.add(idx)
            args = []
            signatures[str(idx)] = []
            for pi in range(p0, p0 + pc):
                pn, pt, pp = u(h[352] + 12 * pi, 3)
                assert pt >> 24 == 8 and pi not in ps
                signatures[str(idx)].append(dict(
                    name=s(pn), type=ty(pp), attrs=hx(attrs(t(pp))), default=details.parameters.get(pi, ""),
                    attributes=details.annotation(a, pt)))
                ps.add(pi)
                if not declarations_only:
                    args.append((ty(pp) + " " + s(pn)).rstrip() +
                                (" = " + details.parameters[pi] if pi in details.parameters else ""))
            addr = (
                q(q(mod + ptr_off) + 8 * ((token & 0xFFFFFF) - 1))
                if mod and backed(q(mod + ptr_off))
                else None
            )
            if addr is None:
                missing += 1
            assert not addr or executable(addr), hex(addr)
            nrv += bool(addr)
            rtok = details.get("methods", idx, "returnToken")
            if addr and nm in CALLER_TYPES and n.startswith("get_"):
                callers.append(addr)
            members_data["methods"].append(dict(
                index=str(idx), token=hx(token), RVA=hx(addr), name=n, returnType=ret, flags=hx(fl),
                slot=H(z + 16), displayName=details.display(idx, True),
                constraints=details.constraints.get((True, idx), ""), attributes=details.annotation(a, token),
                returnAttributes=details.annotation(a, rtok, "return: ")))
            if not declarations_only:
                ida.methods[idx] = addr
                print(
                    "    "
                    + ("static " if fl & 16 else "")
                    + ret
                    + " "
                    + details.display(idx, True)
                    + "("
                    + ", ".join(args)
                    + "); // "
                    + hx(token)
                    + " RVA "
                    + (hx(addr) or "unknown"),
                    file=dump,
                )
        if not declarations_only:
            print("}", file=dump)
        listing.write_type(row, members_data, signatures, details.nested.get(i, ()))
details.counts["unmatchedAttributeBlocks"] = len(details.attributes) - len(details.used_attributes)
if details.counts["unmatchedAttributeBlocks"]:
    print("Unmatched attribute blocks:", details.counts["unmatchedAttributeBlocks"])
if not declarations_only:
    print("Nonzero RVAs", nrv, "not file-backed", missing, "field offsets", nf)
    assert nf == h[96], "Incomplete field offsets"

assert len(ms) == M and min(ms) == 0 and max(ms) == M - 1
assert set(range(N)) == seen
assert [len(seen), len(ms), len(fs), len(ps)] == [
    h[144],
    h[136],
    h[96],
    h[312],
], "Incomplete metadata"
for f in handles:
    f.close()
if declarations_only:
    listing.write_manifest(out, details.counts)
    out.rename(dest)
    tmp.cleanup()
    print("Saved", dest)
    sys.exit(0)
header_words = struct.unpack_from("<95I", orig)
for info in tables.values():
    info["headerOffsetCandidates"] = [
        4 * i for i, x in enumerate(header_words) if x == info["offset"]
    ]
    info["headerCountCandidates"] = [
        4 * i for i, x in enumerate(header_words) if x == info["count"]
    ]
layout = dict(
    sha256=digest,
    metadata=hex(base),
    length=end,
    strings=pool,
    stringSize=string_size,
    interfaces=h[40],
    genericParameters=h[292],
    genericName=gname,
    tables=tables,
    registration=dict(types=hex(typetab), count=nt, fields=hex(fieldtab)),
    typeData=dataoff,
    kind=[kindoff, kindshift],
    attrs=[attroff, attrshift],
    byref=[refOff, refBit],
    generic=[generic, inst, argcount],
    array=[element, rank],
    moduleRelativeToName=dict(count=count_off, pointers=ptr_off),
)
(out / "layout.json").write_text(json.dumps(layout, indent=2))
try:
    status = scan(b, False, load, out, digest, exports, callers)
    print("API", status["entries"], status["evidence"], "unresolved", status["unresolved"])
    print("Native layout fields", status["layout_fields"])
except (ValueError, IndexError, KeyError, struct.error) as err:
    (out / "api-status.json").write_text(json.dumps(dict(error=str(err), runtime_tested=False, sha256=digest)))
    print("API scan failed:", err)
    status = None
ida_counts = ida.write(out, "arm64-v8a", digest, b, load)
ida_counts["typeSizes"] = size_source
print("IDA", ida_counts, flush=True)
(out / "manifest.json").write_text(
    json.dumps(
        dict(
            profile=profile,
            architecture="arm64-v8a",
            sha256=digest,
            metadataRVA=hex(base),
            images=h[108],
            types=len(seen),
            methods=len(ms),
            fields=len(fs),
            parameters=len(ps),
            notFileBacked=missing,
            nonzeroRVA=nrv,
            literalOffsetBase="metadata.raw",
            ida=ida_counts,
            **details.counts,
        ),
        indent=2,
    )
)
out.rename(dest)
tmp.cleanup()
print("Saved", dest)
if not status or not status["entries"]:
    sys.exit(2)
