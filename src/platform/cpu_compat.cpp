// SPDX-License-Identifier: AGPL-3.0-or-later
//
// Instructions of the console CPU (Zen 2) that older PC CPUs lack. Titles are compiled for the
// console and may use them unconditionally; on a host without one, the first execution at each site
// faults (STATUS_ILLEGAL_INSTRUCTION) and the site is rewritten in place to an instruction the host
// has, of the same length and at least the same effect, so every site faults once.
//
//   CLWB m8         66 0F AE /6   write a cache line back (the line may stay cached)
//   CLFLUSHOPT m8   66 0F AE /7   write it back and evict it      (the replacement)
//   CLFLUSH m8         0F AE /7   the same, ordered               (without CLFLUSHOPT: the 66
//                                 prefix becomes a DS override, which 64-bit code ignores)
//
// The encodings and CPUID bits are the public ones of the AMD64 and Intel architecture manuals
// (docs/provenance.md).
#include <windows.h>
#include <intrin.h>

#include <atomic>
#include <cstdint>
#include <cstring>

#include "xsl/log.h"
#include "xsl_platform.h"

#define CH "platform"

namespace {
bool g_clflushopt = false;
SRWLOCK g_lock = SRWLOCK_INIT;

bool legacy_prefix(uint8_t b) {
    return b == 0x66 || b == 0x67 || b == 0x2E || b == 0x36 || b == 0x3E || b == 0x26 || b == 0x64 || b == 0x65;
}

// An instruction of the 0F AE group with a memory operand at p: the ModRM byte's offset and the
// operand-size (66) prefix's offset (-1 without one), or false.
bool decode_0fae_mem(const uint8_t* p, int* modrm, int* opsize) {
    int i = 0;
    *opsize = -1;
    for (; i < 4 && legacy_prefix(p[i]); i++)
        if (p[i] == 0x66) *opsize = i;
    if (p[i] >= 0x40 && p[i] <= 0x4F) i++;  // REX
    if (p[i] != 0x0F || p[i + 1] != 0xAE || (p[i + 2] >> 6) == 3) return false;
    *modrm = i + 2;
    return true;
}

void note_site(const void* at, const char* what) {
    static std::atomic<int> logged{0};
    if (logged.fetch_add(1) >= 32) return;
    HMODULE m = nullptr;
    char name[MAX_PATH];
    if (!GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, (LPCSTR)at, &m) ||
        !GetModuleFileNameA(m, name, MAX_PATH)) {
        XSL_INFO(CH, "%s at %p (the host CPU lacks it)", what, at);   // generated code, outside any module
        return;
    }
    const char* base = strrchr(name, '\\');
    XSL_INFO(CH, "%s at %s+%llx (the host CPU lacks it)", what, base ? base + 1 : name,
             (unsigned long long)((const uint8_t*)at - (const uint8_t*)m));
}

LONG CALLBACK on_illegal_instruction(EXCEPTION_POINTERS* e) {
    if (e->ExceptionRecord->ExceptionCode != EXCEPTION_ILLEGAL_INSTRUCTION) return EXCEPTION_CONTINUE_SEARCH;
    uint8_t* p = (uint8_t*)e->ExceptionRecord->ExceptionAddress;  // fetched, so readable
    int m, opsize;
    if (!decode_0fae_mem(p, &m, &opsize)) return EXCEPTION_CONTINUE_SEARCH;
    LONG result = EXCEPTION_CONTINUE_SEARCH;
    AcquireSRWLockExclusive(&g_lock);
    unsigned reg = (p[m] >> 3) & 7;
    bool clwb = reg == 6 && opsize >= 0, flushopt = reg == 7 && opsize >= 0, flush = reg == 7 && opsize < 0;
    if ((flushopt && g_clflushopt) || flush) {
        result = EXCEPTION_CONTINUE_EXECUTION;  // another thread rewrote the site meanwhile
    } else if (clwb || flushopt) {
        DWORD old;
        if (VirtualProtect(p, m + 1, PAGE_EXECUTE_READWRITE, &old)) {
            // The ModRM byte first: the intermediate form is CLFLUSHOPT, which faults back here
            // (never the 0F AE /6 without a prefix, XSAVEOPT).
            p[m] = (uint8_t)(p[m] | 0x38);
            if (!g_clflushopt) p[opsize] = 0x3E;
            VirtualProtect(p, m + 1, old, &old);
            FlushInstructionCache(GetCurrentProcess(), p, m + 1);
            note_site(p, clwb ? (g_clflushopt ? "CLWB rewritten as CLFLUSHOPT" : "CLWB rewritten as CLFLUSH")
                              : "CLFLUSHOPT rewritten as CLFLUSH");
            result = EXCEPTION_CONTINUE_EXECUTION;
        }
    }
    ReleaseSRWLockExclusive(&g_lock);
    return result;
}
}  // namespace

namespace xsl::platform {
void install_cpu_compat() {
    int r[4];
    __cpuid(r, 0);
    bool clwb = false;
    if (r[0] >= 7) {
        __cpuidex(r, 7, 0);
        clwb = (r[1] >> 24) & 1;
        g_clflushopt = (r[1] >> 23) & 1;
    }
    if (clwb) return;
    AddVectoredExceptionHandler(1, on_illegal_instruction);
    XSL_INFO(CH, "host CPU without CLWB: cache write-backs are rewritten as %s where the title uses them",
             g_clflushopt ? "CLFLUSHOPT" : "CLFLUSH");
}
}  // namespace xsl::platform
