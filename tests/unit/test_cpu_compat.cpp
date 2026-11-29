// SPDX-License-Identifier: MIT
//
// CLWB on a host without it (cpu_compat.cpp): code using CLWB runs, and on such a host each site is
// rewritten once (to CLFLUSHOPT, or CLFLUSH with a DS override); on a host with CLWB it is left alone.
#include <windows.h>
#include <intrin.h>

#include <cstdint>
#include <cstdio>
#include <cstring>

#include "xsl_platform.h"

int main() {
    int r[4];
    __cpuidex(r, 7, 0);
    bool clwb = (r[1] >> 24) & 1, clflushopt = (r[1] >> 23) & 1;
    xsl::platform::install_cpu_compat();

    // f(p): CLWB [rcx]; MOV r9, rcx; CLWB [r9] (REX.B form); RET
    static const uint8_t code[] = {0x66, 0x0F, 0xAE, 0x31, 0x49, 0x89, 0xC9, 0x66, 0x41, 0x0F, 0xAE, 0x31, 0xC3};
    auto* page = (uint8_t*)VirtualAlloc(nullptr, 4096, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    memcpy(page, code, sizeof code);
    DWORD old;
    VirtualProtect(page, 4096, PAGE_EXECUTE_READ, &old);
    alignas(64) static uint8_t line[64] = {1};
    auto f = (void (*)(void*))page;
    for (int i = 0; i < 3; i++) f(line);  // the first call faults at each site, the later ones do not

    int fails = 0;
    auto expect = [&](int at, uint8_t want, const char* what) {
        if (page[at] != want) { printf("FAIL %s: byte %d is %02x, expected %02x\n", what, at, page[at], want); fails++; }
    };
    if (clwb) {
        expect(3, 0x31, "CLWB host leaves the site");
        expect(11, 0x31, "CLWB host leaves the REX site");
    } else {
        expect(3, 0x39, "ModRM /6 -> /7");
        expect(11, 0x39, "REX form ModRM /6 -> /7");
        expect(0, clflushopt ? 0x66 : 0x3E, "prefix");
        expect(7, clflushopt ? 0x66 : 0x3E, "REX form prefix");
    }
    printf("%s: host %s CLWB, %s CLFLUSHOPT\n", fails ? "FAIL" : "PASS", clwb ? "has" : "lacks", clflushopt ? "has" : "lacks");
    return fails ? 1 : 0;
}
