// Fault-tolerant reads of game memory (process_vm_readv on ourselves).
#pragma once
#include <cerrno>
#include <cstdint>
#include <cstring>
#include <sys/uio.h>
#include <unistd.h>

static inline bool safe_read(uintptr_t addr, void* out, size_t n) {
    if (!addr || addr < 0x10000) return false;
    iovec local{out, n}, remote{reinterpret_cast<void*>(addr), n};
    ssize_t r;
    do { r = process_vm_readv(getpid(), &local, 1, &remote, 1, 0); } while (r < 0 && errno == EINTR);
    return r == static_cast<ssize_t>(n);
}
static inline bool safe_read_u64(uintptr_t addr, uint64_t& out) { return safe_read(addr, &out, 8); }
static inline bool safe_read_ptr(uintptr_t addr, void*& out) {
    uint64_t v = 0;
    if (!safe_read_u64(addr, v)) return false;
    out = reinterpret_cast<void*>(v);
    return true;
}
// Reads a NUL-terminated string safely, returns false on fault / empty / too long.
static inline bool safe_read_cstr(uintptr_t addr, char* out, size_t cap) {
    if (!addr || !out || cap < 2) return false;
    out[0] = 0;
    // read page-wise until NUL
    size_t done = 0;
    while (done + 1 < cap) {
        size_t to_page_end = 4096 - ((addr + done) & 4095);
        size_t chunk = to_page_end;
        if (chunk > cap - 1 - done) chunk = cap - 1 - done;
        char tmp[4096];
        if (!safe_read(addr + done, tmp, chunk)) return done > 0;
        for (size_t i = 0; i < chunk; ++i) {
            out[done + i] = tmp[i];
            if (tmp[i] == 0) return true;
        }
        done += chunk;
    }
    out[cap - 1] = 0;
    return true;
}
