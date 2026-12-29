/* psx_fiber: two fibers hand over to each other and find everything as they left it: locals the compiler keeps in
 * callee-saved registers, floating point, their own stack. Built twice, with the host's backend and with the switch
 * Android uses (PSX_FIBER_OWN_SWITCH). */
#include "psx_fiber.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

#define CHECK(c) do { if (!(c)) { printf("FAIL line %d: %s\n", __LINE__, #c); exit(1); } } while (0)
#define ROUNDS 1000

static psx_fiber_t s_home, s_a, s_b;
static int s_count;

static void work(psx_fiber_t self, psx_fiber_t other, uint64_t seed, int last) {
    volatile uint8_t big[4096];
    uint64_t v[8];
    double d = (double)seed;
    CHECK(((uintptr_t)__builtin_frame_address(0) & 15) == 0);
    for (int i = 0; i < 8; i++) v[i] = seed + (uint64_t)i;
    for (int i = 0; i < 4096; i++) big[i] = (uint8_t)(seed + (uint64_t)i);
    for (int n = 0; n < ROUNDS / 2; n++) {
        CHECK(psx_fiber_current() == self);
        s_count++;
        for (int i = 0; i < 8; i++) v[i] = v[i] * 3 + 1;
        const double before = d = d * 1.5 / 1.25;
        const uint64_t sum = v[0] ^ v[1] ^ v[2] ^ v[3] ^ v[4] ^ v[5] ^ v[6] ^ v[7];
        psx_fiber_switch(other);
        CHECK(d == before);
        CHECK(sum == (v[0] ^ v[1] ^ v[2] ^ v[3] ^ v[4] ^ v[5] ^ v[6] ^ v[7]));
    }
    for (int i = 0; i < 4096; i++) CHECK(big[i] == (uint8_t)(seed + (uint64_t)i));
    psx_fiber_switch(last ? s_home : other);
    abort();
}

static void run_a(void *arg) { CHECK(arg == &s_a); work(s_a, s_b, 11, 0); }
static void run_b(void *arg) { CHECK(arg == &s_b); work(s_b, s_a, 7000000, 1); }

int main(void) {
    s_home = psx_fiber_convert_thread();
    CHECK(s_home && psx_fiber_current() == s_home);
    CHECK(psx_fiber_convert_thread() == s_home);
    s_a = psx_fiber_create(65536, run_a, &s_a);
    s_b = psx_fiber_create(65536, run_b, &s_b);
    CHECK(s_a && s_b);
    psx_fiber_switch(s_a);
    CHECK(psx_fiber_current() == s_home);
    CHECK(s_count == ROUNDS);
    psx_fiber_destroy(s_a);
    psx_fiber_destroy(s_b);
    puts("psx_fiber ok");
    return 0;
}
