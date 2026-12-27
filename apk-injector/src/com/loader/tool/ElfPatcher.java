package com.loader.tool;

import java.io.IOException;
import java.nio.ByteBuffer;
import java.nio.ByteOrder;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.List;

/**
 * Port of injector/patch_main.py: makes a libmain.so load our payload at startup.
 *
 * <p>The device told us the first version was too optimistic: the game's own libmain.so has <b>no PT_NOTE</b>
 * program header, so "repurpose PT_NOTE" has nothing to repurpose and the deploy failed on the phone. This class
 * therefore tries a chain of strategies and reports which one was used:
 *
 * <ol>
 *   <li>{@code note}   - PT_NOTE becomes PT_LOAD(R|X) with a 7-instruction dlopen stub, DT_RELACOUNT becomes DT_INIT.
 *       No runtime impact, only possible when the library keeps a note segment;</li>
 *   <li>{@code append} - a <i>new</i> program header entry is written into free space after the phdr table and
 *       e_phnum is bumped, so every existing phdr keeps its meaning;</li>
 *   <li>{@code ehframe}- PT_GNU_EH_FRAME becomes the stub segment: this one library loses its fast unwind tables,
 *       backtraces still work through frame pointers;</li>
 *   <li>{@code relro}  - PT_GNU_RELRO becomes the stub segment: this one library loses RELRO (its .data.rel.ro stays
 *       writable).</li>
 * </ol>
 *
 * <p>The first strategy that fits wins; a strategy that does not fit is skipped with a reason. RELRO is present on
 * every bionic library, so a normal libmain.so always finds one of these. (A DT_NEEDED-based variant was considered and
 * dropped: it needs spare .dynstr space, which no file we could test had, and untested file surgery has no business in
 * a path that can stop the game from launching.)
 *
 * <p>Every structural assumption is checked before a single byte is written, and a strategy that does not fit is
 * abandoned with a message. The caller gets either a patched copy or an exception listing why each strategy failed -
 * never a half-written library, which would stop the game from launching.
 */
final class ElfPatcher {

    private static final long PAGE = 0x4000L;         // 16 KB: Android 15+ page size, harmless below
    private static final long VA_FLOOR = 0x10000L;    // stay clear of the linker's reserved area
    private static final int PT_LOAD = 1, PT_DYNAMIC = 2, PT_NOTE = 4;
    private static final long PT_GNU_EH_FRAME = 0x6474E550L, PT_GNU_RELRO = 0x6474E552L;
    private static final int PF_X = 1, PF_R = 4;

    private static final long DT_NULL = 0, DT_STRTAB = 5, DT_SYMTAB = 6, DT_PLTRELSZ = 2,
            DT_JMPREL = 23, DT_STRSZ = 10, DT_INIT = 12, DT_SYMBOLIC = 16, DT_RELACOUNT = 0x6FFFFFF9L;

    static final String[] STRATEGIES = {"note", "append", "ehframe", "relro"};

    private ElfPatcher() {}

    /** Thrown when one strategy does not fit the file; the next one is tried. */
    static final class Fail extends Exception {
        Fail(String message) { super(message); }
    }

    static final class Result {
        final byte[] data;
        final String strategy;
        final String detail;
        final String payloadName;
        /** Half-open file ranges this patch rewrote: the program header, the dynamic entry and the stub segment. */
        final int[][] patchRanges;

        Result(byte[] data, String strategy, String detail, String payloadName, int[][] patchRanges) {
            this.data = data;
            this.strategy = strategy;
            this.detail = detail;
            this.payloadName = payloadName;
            this.patchRanges = patchRanges;
        }

        /** True when {@code other} is exactly this patched image - differences are allowed only inside patchRanges. */
        boolean matchesPatched(byte[] other) {
            if (other == null || other.length != data.length) return false;
            for (int i = 0; i < data.length; i++) {
                if (data[i] == other[i]) continue;
                boolean inside = false;
                for (int[] r : patchRanges) {
                    if (i >= r[0] && i < r[1]) { inside = true; break; }
                }
                if (!inside) return false;
            }
            return true;
        }
    }

    /**
     * @param src      original libmain.so
     * @param libName  payload file name the loader should pick up
     * @param strategy "auto" or one of {@link #STRATEGIES}
     */
    static Result patch(byte[] src, String libName, String strategy) throws IOException {
        if (alreadyPatched(src)) {
            throw new IOException("файл уже пропатчен (DT_INIT указывает на наш стаб). Оригинал нужно брать из base.apk "
                    + "игры: после успешного деплоя файл на диске - уже патченная версия.");
        }
        final String[] order = "auto".equals(strategy) ? STRATEGIES : new String[] {strategy};
        final List<String> errors = new ArrayList<>();
        for (String kind : order) {
            try {
                return attempt(src, libName, kind);
            } catch (Fail e) {
                errors.add(kind + ": " + e.getMessage());
            }
        }
        final StringBuilder sb = new StringBuilder("ни одна стратегия не подошла:\n");
        for (String e : errors) sb.append("  ").append(e).append('\n');
        throw new IOException(sb.toString().trim());
    }

    private static Result attempt(byte[] src, String libName, String kind) throws Fail, IOException {
        final ByteBuffer d = le(src);
        final int phoff = (int) u64(d, 0x20);
        final int phentsize = u16(d, 0x36);
        final int phnum = u16(d, 0x38);
        if (phnum <= 0 || phnum > 128) throw new Fail("странное число program header'ов: " + phnum);
        final List<long[]> ph = readPhdrs(d, phoff, phentsize, phnum);
        final int dynIdx = indexOf(ph, PT_DYNAMIC);
        if (dynIdx < 0) throw new Fail("нет PT_DYNAMIC");

        // ---- pick the program header this strategy spends ----
        final long[] slot;
        final boolean append = "append".equals(kind);
        if (append) {
            final int gap = firstUsedOffset(d, ph, phoff + phnum * phentsize);
            if (gap - (phoff + phnum * phentsize) < phentsize) {
                throw new Fail("после таблицы phdr свободно " + (gap - (phoff + phnum * phentsize))
                        + " байт, нужно " + phentsize);
            }
            slot = new long[] {0, 0, 0, 0, 0, 0, phoff + phnum * phentsize};
        } else {
            final long type = "note".equals(kind) ? PT_NOTE : "ehframe".equals(kind) ? PT_GNU_EH_FRAME : PT_GNU_RELRO;
            final int idx = indexOf(ph, type);
            if (idx < 0) throw new Fail("в файле нет phdr типа 0x" + Long.toHexString(type));
            slot = ph.get(idx);
        }

        // ---- dlopen via the PLT (dlopen is already imported by libmain) ----
        final long dlopenSlot = dlopenGotSlot(d, ph);
        final long pltVa = findPlt(ph, d, dlopenSlot);
        if (pltVa < 0) throw new Fail("не найден PLT-стаб, ведущий к GOT-слоту dlopen");

        // ---- where the stub goes: fresh 16K-aligned page above everything, appended to the file ----
        long loadEnd = 0;
        for (long[] p : ph) if (p[0] == PT_LOAD) loadEnd = Math.max(loadEnd, p[3] + p[5]);
        final long segVa = Math.max(VA_FLOOR, align(loadEnd, PAGE));
        final long segOff = align(Math.max(src.length, PAGE), PAGE);
        if ((segVa % PAGE) != (segOff % PAGE)) throw new Fail("несовпадение vaddr/offset по странице");

        final byte[] nameBytes = (libName + "\u0000").getBytes("US-ASCII");
        final int stubLen = 7 * 4 + nameBytes.length;
        if (stubLen > PAGE) throw new Fail("имя библиотеки слишком длинное");

        // ---- DT_RELACOUNT (or DT_SYMBOLIC) becomes DT_INIT ----
        final long[] dynEntry = findFreeDynamicEntry(d, ph.get(dynIdx));
        if (dynEntry == null) throw new Fail("в .dynamic нет свободной записи (ни DT_RELACOUNT, ни DT_SYMBOLIC)");

        final byte[] out = new byte[(int) segOff + stubLen];
        System.arraycopy(src, 0, out, 0, src.length);
        final ByteBuffer o = le(out);

        final int hdr = (int) slot[6];
        put32(o, hdr, PT_LOAD);
        put32(o, hdr + 4, PF_R | PF_X);
        put64(o, hdr + 8, segOff);
        put64(o, hdr + 16, segVa);
        put64(o, hdr + 24, segVa);
        put64(o, hdr + 32, stubLen);
        put64(o, hdr + 40, stubLen);
        put64(o, hdr + 48, PAGE);
        if (append) put16(o, 0x38, phnum + 1);

        put64(o, (int) dynEntry[0], DT_INIT);
        put64(o, (int) dynEntry[0] + 8, segVa);

        final int s = (int) segOff;
        put32(o, s, 0xA9BF7BFD);                          // stp x29, x30, [sp, #-16]!
        put32(o, s + 4, 0x910003FD);                      // mov x29, sp
        put32(o, s + 8, adr(0, segVa + 8, segVa + 28));   // adr x0, payload name
        put32(o, s + 12, 0x52800041);                     // movz w1, #2 (RTLD_NOW)
        put32(o, s + 16, bl(segVa + 16, pltVa));          // bl dlopen@plt
        put32(o, s + 20, 0xA8C17BFD);                     // ldp x29, x30, [sp], #16
        put32(o, s + 24, 0xD65F03C0);                     // ret
        System.arraycopy(nameBytes, 0, out, s + 28, nameBytes.length);

        final String detail = String.format(java.util.Locale.US,
                "стратегия %s, phdr по 0x%x, seg va=0x%x off=0x%x size=%d, %s -> DT_INIT, dlopen@plt=0x%x",
                kind, slot[6], segVa, segOff, stubLen, dynEntry[1] == DT_RELACOUNT ? "DT_RELACOUNT" : "DT_SYMBOLIC",
                pltVa);
        return new Result(out, kind, detail, libName, new int[][] {
            {hdr, hdr + 56},                       // the program header we spent
            {(int) dynEntry[0], (int) dynEntry[0] + 16},  // DT_INIT
            {s, s + stubLen},                      // stub + payload name
        });
    }

    /** First file offset at or after {@code tableEnd} that already holds something. */
    private static int firstUsedOffset(ByteBuffer d, List<long[]> ph, int tableEnd) throws Fail {
        long best = Long.MAX_VALUE;
        final int shoff = (int) u64(d, 0x28);
        final int shentsize = u16(d, 0x3A);
        final int shnum = u16(d, 0x3C);
        if (shoff != 0 && shnum > 0 && shoff >= tableEnd) {
            for (int i = 0; i < shnum; i++) {
                final int base = shoff + i * shentsize;
                final long off = u64(d, base + 24);
                final long size = u64(d, base + 32);
                if (size > 0 && off >= tableEnd) best = Math.min(best, off);
            }
        }
        for (long[] p : ph) {
            if (p[4] > 0 && p[2] >= tableEnd) best = Math.min(best, p[2]);
        }
        if (shoff >= tableEnd) best = Math.min(best, shoff);
        if (best == Long.MAX_VALUE) throw new Fail("не понять, что идёт после таблицы phdr");
        return (int) best;
    }

    private static long dlopenGotSlot(ByteBuffer d, List<long[]> ph) throws Fail, IOException {
        long symtabVa = -1, strtabVa = -1, jmprelVa = -1, pltrelsz = -1;
        final int dynIdx = indexOf(ph, PT_DYNAMIC);
        final long dynOff = ph.get(dynIdx)[2], dynSize = ph.get(dynIdx)[4];
        for (int k = 0; k < dynSize / 16; k++) {
            final long tag = u64(d, (int) dynOff + k * 16);
            final long val = u64(d, (int) dynOff + k * 16 + 8);
            if (tag == DT_NULL) break;
            if (tag == DT_SYMTAB) symtabVa = val;
            else if (tag == DT_STRTAB) strtabVa = val;
            else if (tag == DT_JMPREL) jmprelVa = val;
            else if (tag == DT_PLTRELSZ) pltrelsz = val;
        }
        if (symtabVa < 0 || strtabVa < 0 || jmprelVa < 0 || pltrelsz <= 0) {
            throw new Fail("в .dynamic нет symtab/strtab/jmprel");
        }
        final int symtab = (int) v2o(ph, symtabVa);
        final int strtab = (int) v2o(ph, strtabVa);
        final int jmprel = (int) v2o(ph, jmprelVa);
        final int relCount = (int) (pltrelsz / 24);
        for (int i = 0; i < relCount; i++) {
            final int rel = jmprel + i * 24;
            final long rOffset = u64(d, rel);
            final long rInfo = u64(d, rel + 8);
            final long symIdx = rInfo >>> 32;
            final int stName = (int) u32(d, (int) (symtab + symIdx * 24));
            if ("dlopen".equals(cstr(d, strtab + stName))) return rOffset;
        }
        throw new Fail("libmain.so не импортирует dlopen (нет в .rela.plt)");
    }

    /** DT_RELACOUNT -> DT_INIT slot, falling back to DT_SYMBOLIC; null when neither is present. */
    private static long[] findFreeDynamicEntry(ByteBuffer d, long[] dyn) {
        long symbolic = -1;
        final int total = (int) (dyn[4] / 16);
        for (int k = 0; k < total; k++) {
            final int pos = (int) dyn[2] + k * 16;
            final long tag = u64(d, pos);
            if (tag == DT_NULL) break;
            if (tag == DT_RELACOUNT) return new long[] {pos, DT_RELACOUNT};
            if (tag == DT_SYMBOLIC) symbolic = pos;
        }
        return symbolic >= 0 ? new long[] {symbolic, DT_SYMBOLIC} : null;
    }

    private static long findPlt(List<long[]> ph, ByteBuffer d, long dlopenSlot) {
        for (long[] p : ph) {
            if (p[0] != PT_LOAD || (p[1] & PF_X) == 0) continue;
            final int start = (int) p[2];
            final int end = (int) Math.min(p[2] + p[4] - 16, Integer.MAX_VALUE - 16);
            for (int pc = start; pc + 16 <= end; pc += 16) {
                final int w0 = (int) u32(d, pc);
                final int w1 = (int) u32(d, pc + 4);
                final int w3 = (int) u32(d, pc + 12);
                if ((w0 & 0x9F00001F) != 0x90000010) continue;   // adrp x16, page
                if ((w1 & 0xFFC003FF) != 0xF9400211) continue;   // ldr x17, [x16, #imm]
                if ((w3 & 0xFFFFFC1F) != 0xD61F0000) continue;   // br x17
                long imm = ((w0 >> 5) & 0x7FFFFL) << 2 | ((w0 >> 29) & 3L);
                if ((imm & (1L << 20)) != 0) imm -= 1L << 21;
                final long pcVa = p[3] + (pc - p[2]);
                final long page = (pcVa & ~0xFFFL) + (imm << 12);
                final long got = page + (((w1 >> 10) & 0xFFFL) << 3);
                if (got == dlopenSlot) return pcVa;
            }
        }
        return -1;
    }

    private static List<long[]> readPhdrs(ByteBuffer d, int phoff, int phentsize, int phnum) {
        final List<long[]> ph = new ArrayList<>();
        for (int i = 0; i < phnum; i++) {
            final int base = phoff + i * phentsize;
            ph.add(new long[] {
                u32(d, base),        // 0 type
                u32(d, base + 4),    // 1 flags
                u64(d, base + 8),    // 2 offset
                u64(d, base + 16),   // 3 vaddr
                u64(d, base + 32),   // 4 filesz
                u64(d, base + 40),   // 5 memsz
                base                 // 6 header position
            });
        }
        return ph;
    }

    private static int indexOf(List<long[]> ph, long type) {
        for (int i = 0; i < ph.size(); i++) if (ph.get(i)[0] == type) return i;
        return -1;
    }

    private static long v2o(List<long[]> ph, long va) throws IOException {
        for (long[] p : ph) {
            if (p[0] == PT_LOAD && va >= p[3] && va < p[3] + p[4]) return p[2] + (va - p[3]);
        }
        throw new IOException("vaddr 0x" + Long.toHexString(va) + " не отображён ни одним PT_LOAD");
    }

    /**
     * Re-points an already patched library at a new payload name without touching anything structural: the stub
     * segment created by an earlier deploy stays where it is, only its {@code adr} string is rewritten (and the segment
     * is extended when the new name does not fit). This is the path for a device whose libmain.so is already patched and
     * whose pristine copy could not be found in any APK - without it the only way forward would be a reinstall.
     */
    static Result repatchInPlace(byte[] src, String libName) throws IOException {
        final ByteBuffer d = le(src);
        final List<long[]> ph = readPhdrs(d, (int) u64(d, 0x20), u16(d, 0x36), u16(d, 0x38));
        final int dynIdx = indexOf(ph, PT_DYNAMIC);
        if (dynIdx < 0) throw new IOException("нет PT_DYNAMIC");
        long init = 0;
        final long dynOff = ph.get(dynIdx)[2], dynSize = ph.get(dynIdx)[4];
        for (int k = 0; k < dynSize / 16; k++) {
            final long tag = u64(d, (int) dynOff + k * 16);
            if (tag == DT_NULL) break;
            if (tag == DT_INIT) init = u64(d, (int) dynOff + k * 16 + 8);
        }
        if (init == 0) throw new IOException("файл не пропатчен (нет DT_INIT)");
        long[] seg = null;
        for (long[] p : ph) {
            if (p[0] == PT_LOAD && p[3] == init && p[4] <= 0x400) seg = p;
        }
        if (seg == null) throw new IOException("DT_INIT указывает не на наш стаб");

        // find the adr that loads the payload name
        final int segOff = (int) seg[2];
        final int insns = (int) (seg[4] / 4);
        int strVa = -1;
        for (int i = 0; i < insns; i++) {
            final int w = (int) u32(d, segOff + i * 4);
            if ((w & 0x9F000000) != 0x10000000) continue;
            long imm = ((w >> 5) & 0x7FFFFL) << 2 | ((w >> 29) & 3L);
            if ((imm & (1L << 20)) != 0) imm -= 1L << 21;
            final long target = seg[3] + i * 4L + imm;
            if (target >= seg[3] && target < seg[3] + seg[4]) { strVa = (int) target; break; }
        }
        if (strVa < 0) throw new IOException("в стабе нет adr на имя библиотеки");
        final int strOff = segOff + (strVa - (int) seg[3]);
        final byte[] nameBytes = (libName + "\u0000").getBytes("US-ASCII");
        final long needEnd = (long) strOff + nameBytes.length;

        byte[] out;
        if (needEnd <= (long) segOff + seg[4]) {
            out = Arrays.copyOf(src, src.length);
            Arrays.fill(out, strOff, (int) (segOff + seg[4]), (byte) 0);   // clear the old name, keep the padding
        } else {
            if (segOff + seg[4] != src.length) {
                throw new IOException("стаб не в конце файла, расширить сегмент нельзя");
            }
            out = Arrays.copyOf(src, (int) needEnd);
        }
        System.arraycopy(nameBytes, 0, out, strOff, nameBytes.length);
        final ByteBuffer o = le(out);
        final int hdr = (int) seg[6];
        final long newSize = needEnd - segOff;
        put64(o, hdr + 32, newSize);
        put64(o, hdr + 40, newSize);

        final String detail = String.format(java.util.Locale.US,
                "стратегия re-patch: существующий стаб va=0x%x off=0x%x, имя -> %s, размер сегмента %d",
                seg[3], seg[2], libName, newSize);
        return new Result(out, "repatch", detail, libName,
                new int[][] {{strOff, strOff + nameBytes.length}, {hdr, hdr + 56}});
    }

    /** True when DT_INIT already points at a small segment above the null page - i.e. our stub is in this file. */
    static boolean alreadyPatched(byte[] src) {
        try {
            final ByteBuffer d = le(src);
            final List<long[]> ph = readPhdrs(d, (int) u64(d, 0x20), u16(d, 0x36), u16(d, 0x38));
            final int dynIdx = indexOf(ph, PT_DYNAMIC);
            if (dynIdx < 0) return false;
            long init = 0;
            final long dynOff = ph.get(dynIdx)[2], dynSize = ph.get(dynIdx)[4];
            for (int k = 0; k < dynSize / 16; k++) {
                if (u64(d, (int) dynOff + k * 16) == DT_NULL) break;
                if (u64(d, (int) dynOff + k * 16) == DT_INIT) init = u64(d, (int) dynOff + k * 16 + 8);
            }
            if (init == 0) return false;
            for (long[] p : ph) {
                if (p[0] == PT_LOAD && p[3] == init && p[4] <= 0x400 && p[3] >= VA_FLOOR) return true;
            }
        } catch (RuntimeException e) {
            return false;
        }
        return false;
    }

    /**
     * Human readable summary of the file an operator can send back when every strategy fails: which program headers
     * exist, how much .dynstr padding there is, and whether a phdr slot after the table is free.
     */
    static String describe(byte[] src) {
        try {
            final ByteBuffer d = le(src);
            final int phoff = (int) u64(d, 0x20);
            final int phentsize = u16(d, 0x36);
            final int phnum = u16(d, 0x38);
            final List<long[]> ph = readPhdrs(d, phoff, phentsize, phnum);
            final StringBuilder sb = new StringBuilder();
            sb.append("ELF: ").append(src.length).append(" байт, phdrs=").append(phnum).append('\n');
            for (int i = 0; i < ph.size(); i++) {
                final long[] p = ph.get(i);
                if (p[0] == 0) continue;
                sb.append(String.format(java.util.Locale.US, "  [%d] type=0x%x off=0x%x va=0x%x filesz=%d%n",
                        i, p[0], p[2], p[3], p[4]));
            }
            sb.append("есть PT_NOTE: ").append(indexOf(ph, PT_NOTE) >= 0)
              .append(", PT_GNU_EH_FRAME: ").append(indexOf(ph, PT_GNU_EH_FRAME) >= 0)
              .append(", PT_GNU_RELRO: ").append(indexOf(ph, PT_GNU_RELRO) >= 0).append('\n');
            final int dynIdx = indexOf(ph, PT_DYNAMIC);
            if (dynIdx >= 0) {
                long strtabVa = -1, strsz = -1;
                final long dynOff = ph.get(dynIdx)[2], dynSize = ph.get(dynIdx)[4];
                int total = (int) (dynSize / 16), firstNull = -1;
                for (int k = 0; k < total; k++) {
                    final long tag = u64(d, (int) dynOff + k * 16);
                    if (tag == DT_NULL) { firstNull = k; break; }
                    if (tag == DT_STRTAB) strtabVa = u64(d, (int) dynOff + k * 16 + 8);
                    else if (tag == DT_STRSZ) strsz = u64(d, (int) dynOff + k * 16 + 8);
                }
                if (strtabVa >= 0 && strsz > 0) {
                    final int strtab = (int) v2o(ph, strtabVa);
                    int used = (int) strsz;
                    while (used > 0 && d.get(strtab + used - 1) == 0) used--;
                    sb.append("dynstr: размер ").append(strsz).append(", свободно ").append((int) strsz - used).append('\n');
                }
                sb.append("dynamic: слотов ").append(total).append(", свободных после первого DT_NULL ")
                  .append(firstNull < 0 ? 0 : total - firstNull).append('\n');
            }
            final int tableEnd = phoff + phnum * phentsize;
            try {
                sb.append("после таблицы phdr свободно: ").append(firstUsedOffset(d, ph, tableEnd) - tableEnd).append('\n');
            } catch (Fail e) {
                sb.append("после таблицы phdr: не определить\n");
            }
            return sb.toString().trim();
        } catch (RuntimeException | IOException e) {
            return "не удалось разобрать ELF: " + e;
        }
    }

    private static long align(long v, long a) { return (v + a - 1) / a * a; }

    private static int adr(int rd, long insnVa, long targetVa) throws IOException {
        final long imm = targetVa - insnVa;
        if (imm % 4 != 0) throw new IOException("adr: смещение не кратно 4");
        if (imm < -(1 << 20) || imm >= (1 << 20)) throw new IOException("adr: смещение вне диапазона");
        final int immlo = (int) ((imm >> 0) & 3);
        final int immhi = (int) ((imm >> 2) & 0x7FFFF);
        return 0x10000000 | (immlo << 29) | (immhi << 5) | (rd & 31);
    }

    private static int bl(long insnVa, long targetVa) throws IOException {
        // AArch64: relative to the instruction itself (PC), not PC+4 as on ARM32
        final long imm = targetVa - insnVa;
        if (imm % 4 != 0) throw new IOException("bl: смещение не кратно 4");
        final long imm26 = (imm >> 2) & 0x03FFFFFFL;
        return (int) (0x94000000L | imm26);
    }

    private static ByteBuffer le(byte[] b) { return ByteBuffer.wrap(b).order(ByteOrder.LITTLE_ENDIAN); }

    private static int u16(ByteBuffer d, int off) { return d.getShort(off) & 0xFFFF; }

    private static long u32(ByteBuffer d, int off) { return d.getInt(off) & 0xFFFFFFFFL; }

    private static long u64(ByteBuffer d, int off) { return d.getLong(off); }

    private static void put16(ByteBuffer d, int off, int v) { d.putShort(off, (short) v); }

    private static void put32(ByteBuffer d, int off, int v) { d.putInt(off, v); }

    private static void put64(ByteBuffer d, int off, long v) { d.putLong(off, v); }

    private static String cstr(ByteBuffer d, int off) {
        final StringBuilder sb = new StringBuilder();
        for (int i = off; i < d.capacity() && sb.length() < 128; i++) {
            final byte b = d.get(i);
            if (b == 0) break;
            sb.append((char) (b & 0xFF));
        }
        return sb.toString();
    }
}
