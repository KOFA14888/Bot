#include "econ.h"

#include <link.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

#include "config.h"
#include "log.h"
#include "mem.h"

namespace econ {
namespace {

struct Chain {
    bool parsed = false;
    std::string module;
    uintptr_t rva = 0;
    uintptr_t offs[6] = {0};
    int off_n = 0;
    bool i64 = true;          // confirmed from the dump when the operator sets the chain up
    uintptr_t module_base = 0;
    uint64_t module_extent = 0;
};

Chain g_chain;
uint64_t g_next_try_ms = 0;
uint64_t g_next_read_ms = 0;
bool g_ready = false;
int64_t g_value = 0;
int64_t g_baseline = 0;
bool g_have_baseline = false;
char g_status[192] = "не настроено: нет подтверждённого смещения серебра";

void set_status(const char* text) {
    std::snprintf(g_status, sizeof g_status, "%s", text ? text : "");
}

bool parse_u(const char* s, uintptr_t& out) {
    if (!s || !*s) return false;
    char* end = nullptr;
    const unsigned long long v = std::strtoull(s, &end, 0);
    if (end == s || (end && *end != 0)) return false;
    out = uintptr_t(v);
    return true;
}

bool resolve_module(Chain& c) {
    struct Ctx {
        const std::string* name;
        uintptr_t base;
        uint64_t extent;
    } ctx{&c.module, 0, 0};

    dl_iterate_phdr(
        [](dl_phdr_info* info, size_t, void* p) -> int {
            auto* k = static_cast<Ctx*>(p);
            const char* n = info->dlpi_name;
            if (!n || !*n) return 0;
            if (!std::strstr(n, k->name->c_str())) return 0;
            k->base = info->dlpi_addr;
            uint64_t ext = 0;
            for (int i = 0; i < info->dlpi_phnum; ++i)
                if (info->dlpi_phdr[i].p_type == PT_LOAD)
                    ext = std::max<uint64_t>(ext, info->dlpi_phdr[i].p_vaddr + info->dlpi_phdr[i].p_memsz);
            k->extent = ext;
            return 1;
        },
        &ctx);
    if (!ctx.base || !ctx.extent) return false;
    c.module_base = ctx.base;
    c.module_extent = ctx.extent;
    return true;
}

void parse_chain() {
    g_chain = Chain{};
    if (g_cfg.econ_chain.empty()) {
        set_status("не настроено: нет подтверждённого смещения серебра");
        return;
    }
    // module:rva:off[,off...]:type
    const std::string& s = g_cfg.econ_chain;
    const size_t c1 = s.find(':');
    const size_t c2 = (c1 == std::string::npos) ? std::string::npos : s.find(':', c1 + 1);
    if (c1 == std::string::npos || c2 == std::string::npos) {
        set_status("econ_chain: ожидается module:rva:offsets[:i32|i64]");
        return;
    }
    g_chain.module = s.substr(0, c1);
    if (!parse_u(s.substr(c1 + 1, c2 - c1 - 1).c_str(), g_chain.rva)) {
        set_status("econ_chain: rva не число");
        return;
    }
    std::string rest = s.substr(c2 + 1);
    std::string type = "i64";
    const size_t c3 = rest.rfind(':');
    if (c3 != std::string::npos) {
        type = rest.substr(c3 + 1);
        rest = rest.substr(0, c3);
    }
    g_chain.i64 = (type != "i32");
    size_t start = 0;
    while (start <= rest.size() && g_chain.off_n < 6) {
        const size_t comma = rest.find(',', start);
        const std::string tok = rest.substr(start, comma == std::string::npos ? std::string::npos : comma - start);
        if (!tok.empty()) {
            uintptr_t v = 0;
            if (!parse_u(tok.c_str(), v)) {
                set_status("econ_chain: смещение не число");
                return;
            }
            g_chain.offs[g_chain.off_n++] = v;
        }
        if (comma == std::string::npos) break;
        start = comma + 1;
    }
    g_chain.parsed = true;
    if (!resolve_module(g_chain)) {
        set_status("econ_chain: модуль не загружен");
        g_chain.parsed = false;
        return;
    }
    if (g_chain.rva >= g_chain.module_extent) {
        set_status("econ_chain: rva вне модуля");
        g_chain.parsed = false;
        return;
    }
    set_status("настроено, ждём чтения");
}

bool read_chain(int64_t& out) {
    if (!g_chain.parsed) return false;
    uintptr_t addr = g_chain.module_base + g_chain.rva;
    for (int i = 0; i < g_chain.off_n; ++i) {
        uint64_t p = 0;
        if (!safe_read_u64(addr, p)) return false;
        if (p < 0x10000 || (p >> 48) != 0) return false;   // not a userspace pointer
        addr = uintptr_t(p) + g_chain.offs[i];
    }
    if (g_chain.i64) {
        int64_t v = 0;
        if (!safe_read(addr, &v, sizeof v)) return false;
        out = v;
    } else {
        int32_t v = 0;
        if (!safe_read(addr, &v, sizeof v)) return false;
        out = v;
    }
    // Plausibility: a wallet balance is a finite non-negative number below a billion.
    if (out < 0 || out > 1000000000) return false;
    return true;
}

}  // namespace

void tick(uint64_t now_ms) {
    if (!g_chain.parsed) {
        g_ready = false;   // a broken/absent chain must never leave the previous balance reported as current
        if (!g_cfg.econ_chain.empty() && now_ms >= g_next_try_ms) {
            g_next_try_ms = now_ms + 5000;
            parse_chain();
        }
        return;
    }
    if (now_ms < g_next_read_ms) return;
    g_next_read_ms = now_ms + 1000;
    int64_t v = 0;
    if (read_chain(v)) {
        g_value = v;
        g_ready = true;
        if (!g_have_baseline) {
            g_baseline = v;
            g_have_baseline = true;
        }
        char buf[128];
        std::snprintf(buf, sizeof buf, "серебро: %lld (цепочка подтверждена)", (long long)v);
        set_status(buf);
    } else {
        g_ready = false;
        set_status("цепочка не читается (проверь rva/смещения/тип)");
    }
}

bool ready() { return g_ready; }
int64_t silver() { return g_ready ? g_value : 0; }

int64_t earned_this_match() {
    if (!g_ready || !g_have_baseline) return 0;
    return g_value - g_baseline;
}

void match_start(int64_t baseline) {
    g_baseline = baseline;
    g_have_baseline = true;
}

void match_end() {
    g_have_baseline = false;
}

const char* status() { return g_status; }

}  // namespace econ
