"""BL/B caller finder for work/libunity.so (handles ELF VA->file mapping and imm26 sign)."""
import sys, struct
import numpy as np

def load(path="work/libunity.so"):
    data = open(path, "rb").read()
    phoff = struct.unpack_from("<Q", data, 32)[0]
    phentsize, phnum = struct.unpack_from("<HH", data, 54)
    segs = []
    for i in range(phnum):
        t, fl, off, va, pa, fs, ms, al = struct.unpack_from("<IIQQQQQQ", data, phoff + i * phentsize)
        if t == 1:
            segs.append((off, va, fs, ms, fl))
    return data, segs

def build_index(path="work/libunity.so"):
    data, segs = load(path)
    pcs, tgts = [], []
    for off, va, fs, ms, fl in segs:
        if not (fl & 1) or fs < 4:
            continue
        a = np.frombuffer(data, dtype="<u4", count=fs // 4, offset=off)
        m = (a & 0xFC000000) == 0x94000000
        idx = np.nonzero(m)[0]
        if len(idx) == 0:
            continue
        w = a[idx].astype(np.int64)
        imm = w & 0x03FFFFFF
        imm = np.where(imm >= 0x02000000, imm - 0x04000000, imm)
        pc = va + idx.astype(np.int64) * 4
        pcs.append(pc); tgts.append(pc + (imm << 2))
    return np.concatenate(pcs), np.concatenate(tgts)

if __name__ == "__main__":
    pc, tgt = build_index()
    print("BL total", len(pc), file=sys.stderr)
    for arg in sys.argv[1:]:
        T = int(arg, 0)
        hits = pc[tgt == T]
        print(hex(T), len(hits), [hex(int(h)) for h in hits[:24]])
