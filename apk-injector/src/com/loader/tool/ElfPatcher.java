package com.loader.tool;

import java.io.IOException;
import java.nio.ByteBuffer;
import java.nio.ByteOrder;
import java.util.ArrayList;
import java.util.List;

/**
 * Port of injector/patch_main.py: turns a plain libmain.so into one whose DT_INIT dlopen()s our payload.
 *
 * <p>Same approach as the Python tool, which is the reference implementation and is covered by injector/patch_main.py
 * plus the verification done on a real arm64 ELF:
 *
 * <ul>
 *   <li>the first PT_NOTE program header (unused at runtime) becomes a PT_LOAD(R|X) holding a 7-instruction stub;
 *   <li>DT_RELACOUNT becomes DT_INIT pointing at that stub (dropping the reloc-count hint only costs startup time);
 *   <li>the stub is {@code stp/mov/adr x0,name/movz w1,#RTLD_NOW/bl dlopen@plt/ldp/ret} followed by the payload name;
 *   <li>the new segment is placed on a fresh 16 KB-aligned vaddr above the last PT_LOAD and a 16 KB-aligned file
 *       offset at the end of the file, so it works for any libmain.so size.
 * </ul>
 *
 * <p>Defensive: every structural assumption is checked and a mismatch throws instead of producing a broken library
 * that would brick the game launch.
 */
final class ElfPatcher {

    private static final long PAGE = 0x4000L;         // 16 KB: Android 15+ page size, harmless below
    private static final long VA_FLOOR = 0x10000L;    // stay clear of the linker's reserved area
    private static final int PT_LOAD = 1, PT_DYNAMIC = 2, PT_NOTE = 4;
    private static final int PF_X = 1, PF_R = 4;
    private static final long DT_NULL = 0, DT_STRTAB = 5, DT_SYMTAB = 6, DT_PLTRELSZ = 2, DT_JMPREL = 23,
            DT_RELACOUNT = 0x6FFFFFF9L, DT_INIT = 12;

    private ElfPatcher() {}

    static final class Result {
        final byte[] data;
        final long segmentVa;
        final long segmentOff;
        final long pltVa;
        final String payloadName;

        Result(byte[] data, long segmentVa, long segmentOff, long pltVa, String payloadName) {
            this.data = data;
            this.segmentVa = segmentVa;
            this.segmentOff = segmentOff;
            this.pltVa = pltVa;
            this.payloadName = payloadName;
        }
    }

    static Result patch(byte[] src, String libName) throws IOException {
        final ByteBuffer d = ByteBuffer.wrap(src).order(ByteOrder.LITTLE_ENDIAN);
        if (src.length < 64 || d.get(0) != 0x7F || d.get(1) != 'E' || d.get(2) != 'L' || d.get(3) != 'F') {
            throw new IOException("не ELF");
        }
        if (d.get(4) != 2 || d.get(5) != 1) throw new IOException("нужен ELF64 little-endian");
        final int machine = u16(d, 0x12);
        if (machine != 183) throw new IOException("не AArch64 (e_machine=" + machine + ")");

        final long phoff = u64(d, 0x20);
        final int phentsize = u16(d, 0x36);
        final int phnum = u16(d, 0x38);
        if (phnum <= 0 || phnum > 128) throw new IOException("странное число program header'ов: " + phnum);

        final List<long[]> ph = new ArrayList<>();
        for (int i = 0; i < phnum; i++) {
            final int base = (int) (phoff + (long) i * phentsize);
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

        int noteIdx = -1;
        int dynIdx = -1;
        long loadEnd = 0;
        for (int i = 0; i < ph.size(); i++) {
            final long[] p = ph.get(i);
            if (p[0] == PT_LOAD) loadEnd = Math.max(loadEnd, p[3] + p[5]);
            if (p[0] == PT_NOTE && noteIdx < 0) noteIdx = i;
            if (p[0] == PT_DYNAMIC) dynIdx = i;
        }
        if (noteIdx < 0) throw new IOException("нет PT_NOTE: патчить некуда");
        if (dynIdx < 0) throw new IOException("нет PT_DYNAMIC");

        // ---- dynamic tags ----
        final long[] dynOff = {ph.get(dynIdx)[2], ph.get(dynIdx)[4]};
        long symtabVa = -1, strtabVa = -1, jmprelVa = -1, pltrelsz = -1, relacountPos = -1;
        long relacountValue = -1;
        for (long k = 0; k + 16 <= dynOff[1]; k += 16) {
            final long tag = d.getLong((int) (dynOff[0] + k));
            final long val = d.getLong((int) (dynOff[0] + k + 8));
            if (tag == DT_NULL) break;
            if (tag == DT_SYMTAB) symtabVa = val;
            else if (tag == DT_STRTAB) strtabVa = val;
            else if (tag == DT_JMPREL) jmprelVa = val;
            else if (tag == DT_PLTRELSZ) pltrelsz = val;
            else if (tag == DT_RELACOUNT) { relacountPos = dynOff[0] + k; relacountValue = val; }
        }
        if (symtabVa < 0 || strtabVa < 0 || jmprelVa < 0 || pltrelsz <= 0) {
            throw new IOException("в .dynamic нет symtab/strtab/jmprel");
        }
        if (relacountPos < 0) throw new IOException("нет DT_RELACOUNT: некуда поставить DT_INIT");

        final int symtabOff = (int) v2o(ph, symtabVa);
        final int strtabOff = (int) v2o(ph, strtabVa);
        final int jmprelOff = (int) v2o(ph, jmprelVa);

        // ---- find the .rela.plt slot for dlopen ----
        long dlopenSlot = -1;
        final int relCount = (int) (pltrelsz / 24);
        for (int i = 0; i < relCount; i++) {
            final int rel = jmprelOff + i * 24;
            final long rOffset = u64(d, rel);
            final long rInfo = u64(d, rel + 8);
            final long symIdx = rInfo >>> 32;
            final int stName = (int) u32(d, (int) (symtabOff + symIdx * 24));
            final String name = cstr(d, (int) (strtabOff + stName));
            if ("dlopen".equals(name)) {
                dlopenSlot = rOffset;
                break;
            }
        }
        if (dlopenSlot < 0) throw new IOException("libmain.so не импортирует dlopen");

        // ---- find the PLT entry that jumps through that slot (works without section headers) ----
        final long pltVa = findPlt(ph, d, dlopenSlot);
        if (pltVa < 0) throw new IOException("не найден PLT-стаб, ведущий к GOT-слоту dlopen");

        // ---- placement ----
        long segVa = Math.max(VA_FLOOR, align(loadEnd, PAGE));
        long segOff = align(Math.max(src.length, PAGE), PAGE);
        if ((segVa % PAGE) != (segOff % PAGE)) throw new IOException("несовпадение vaddr/offset по странице");

        final byte[] payload = (libName + "\u0000").getBytes("US-ASCII");
        final int stubLen = 7 * 4 + payload.length;
        if (stubLen > PAGE) throw new IOException("имя библиотеки слишком длинное");
        if (Math.abs((segVa + 28) - (segVa + 8)) >= (1 << 20)) throw new IOException("adr вне диапазона");
        if (Math.abs(pltVa - (segVa + 16)) >= (1L << 27)) throw new IOException("bl вне диапазона");

        final byte[] out = new byte[(int) segOff + stubLen];
        System.arraycopy(src, 0, out, 0, src.length);
        final ByteBuffer o = ByteBuffer.wrap(out).order(ByteOrder.LITTLE_ENDIAN);

        // 1) PT_NOTE -> PT_LOAD(R|X)
        final int hdr = (int) ph.get(noteIdx)[6];
        put32(o, hdr, PT_LOAD);
        put32(o, hdr + 4, PF_R | PF_X);
        put64(o, hdr + 8, segOff);
        put64(o, hdr + 16, segVa);
        put64(o, hdr + 24, segVa);
        put64(o, hdr + 32, stubLen);
        put64(o, hdr + 40, stubLen);
        put64(o, hdr + 48, PAGE);

        // 2) DT_RELACOUNT -> DT_INIT
        put64(o, (int) relacountPos, DT_INIT);
        put64(o, (int) relacountPos + 8, segVa);

        // 3) stub
        final int s = (int) segOff;
        put32(o, s, 0xA9BF7BFD);            // stp x29, x30, [sp, #-16]!
        put32(o, s + 4, 0x910003FD);        // mov x29, sp
        put32(o, s + 8, adr(0, segVa + 8, segVa + 28));   // adr x0, payload name
        put32(o, s + 12, 0x52800041);       // movz w1, #2 (RTLD_NOW)
        put32(o, s + 16, bl(segVa + 16, pltVa));          // bl dlopen@plt
        put32(o, s + 20, 0xA8C17BFD);       // ldp x29, x30, [sp], #16
        put32(o, s + 24, 0xD65F03C0);       // ret
        System.arraycopy(payload, 0, out, s + 28, payload.length);

        return new Result(out, segVa, segOff, pltVa, libName);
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

    private static long v2o(List<long[]> ph, long va) throws IOException {
        for (long[] p : ph) {
            if (p[0] == PT_LOAD && va >= p[3] && va < p[3] + p[4]) return p[2] + (va - p[3]);
        }
        throw new IOException("vaddr 0x" + Long.toHexString(va) + " не отображён ни одним PT_LOAD");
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
        final long imm = targetVa - insnVa;
        if (imm % 4 != 0) throw new IOException("bl: смещение не кратно 4");
        final long imm26 = (imm >> 2) & 0x03FFFFFFL;
        return (int) (0x94000000L | imm26);
    }

    private static int u16(ByteBuffer d, int off) { return d.getShort(off) & 0xFFFF; }

    private static long u32(ByteBuffer d, int off) { return d.getInt(off) & 0xFFFFFFFFL; }

    private static long u64(ByteBuffer d, int off) { return d.getLong(off); }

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
