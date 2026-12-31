/* The production allocator (sys_memory.c, spu_ea_alias.c) with a title that takes and frees the same blocks for each
 * race. Built and run by scripts/check_memory_addresses.py. */
#include "sys_memory.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
uint8_t* vm_base;
uint32_t ppu_vm_size;
uint32_t ppu_hle_inject_base;
uint32_t sysmem_spu_alias_fixup(uint32_t ea);
static int failed;
#define CHECK(name, ...) do { if (!(__VA_ARGS__) && failed++ < 6) printf("FAIL %s: line %d: %s\n", name, __LINE__, #__VA_ARGS__); } while (0)
enum { ANSWER = 0x20100, MB = 0x100000, WHOLE = 213 * MB };
static uint32_t read_be(uint32_t ea) { const uint8_t* p = (const uint8_t*)vm_to_host(ea); return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3]; }
static uint32_t container;
static uint32_t take_from(uint32_t from, uint32_t size, uint32_t flags)   /* 0: no memory */
{
    ppu_context c;
    memset(&c, 0, sizeof c);
    c.gpr[3] = size;
    if (from) { c.gpr[4] = from; c.gpr[5] = flags; c.gpr[6] = ANSWER; } else { c.gpr[4] = flags; c.gpr[5] = ANSWER; }
    const uint32_t rc = (uint32_t)(from ? sys_memory_allocate_from_container(&c) : sys_memory_allocate(&c));
    CHECK("no other error", rc == CELL_OK || rc == (uint32_t)CELL_ENOMEM);
    return rc == CELL_OK ? read_be(ANSWER) : 0;
}
static uint32_t take(uint32_t size) { return take_from(container, size, SYS_MEMORY_PAGE_SIZE_1M); }
static int give(uint32_t address) { ppu_context c; memset(&c, 0, sizeof c); c.gpr[3] = address; return (uint32_t)sys_memory_free(&c) == CELL_OK; }
static uint32_t left(void) { ppu_context c; memset(&c, 0, sizeof c); c.gpr[3] = ANSWER + 16; sys_memory_get_user_memory_size(&c); return read_be(ANSWER + 20); }
static int zero(uint32_t address, uint32_t size) { const uint8_t* p = (const uint8_t*)vm_to_host(address); for (uint32_t i = 0; i < size; i++) if (p[i]) return 0; return 1; }

int main(void)
{
    if (vm_init() != CELL_OK) return 2;
    lv2_syscall_table table;
    memset(&table, 0, sizeof table);
    sys_memory_init(&table);
    { ppu_context c; memset(&c, 0, sizeof c); c.gpr[3] = ANSWER; c.gpr[4] = 100 * MB; CHECK("the container", (uint32_t)sys_memory_container_create(&c) == CELL_OK); container = read_be(ANSWER); }

    const uint32_t stays = take(40 * MB), before = left();
    uint32_t first = 0, second = 0;
    memset(vm_to_host(stays), 0x77, 40 * MB);
    for (int race = 0; race < 300; race++) {   /* 2 MB and 6 MB for each race, as the physics of MotorStorm */
        const uint32_t small = take(2 * MB), large = take(6 * MB);
        CHECK("memory in each race", small && large);
        if (!small || !large) break;
        if (!race) { first = small; second = large; }
        CHECK("the same addresses", small == first && large == second);
        CHECK("new memory is zero", zero(small, 2 * MB) && zero(large, 6 * MB));
        CHECK("the account", left() == before - 8 * MB);
        CHECK("the other address of the SPUs", sysmem_spu_alias_fixup(large + 0x05000000u + 64) == large + 64);
        memset(vm_to_host(small), 0x11, 2 * MB);
        memset(vm_to_host(large), 0x22, 6 * MB);
        CHECK("freed once", give(large) && give(small) && !give(large) && !give(small));
        CHECK("the account after it", left() == before);
    }
    { const uint8_t* p = (const uint8_t*)vm_to_host(stays); uint32_t i = 0; while (i < 40u * MB && p[i] == 0x77) i++; CHECK("the block that stays", i == 40u * MB); }

    /* A block in use, another size and another kind of page get addresses of their own. */
    { const uint32_t a = take(6 * MB), b = take(6 * MB); CHECK("a block in use", a == second && b && b != a && (b >= a + 6 * MB || a >= b + 6 * MB)); give(b);
      const uint32_t c = take(5 * MB); CHECK("a smaller size", c && c != second && c != b); give(c);
      const uint32_t d = take_from(container, 2 * MB, SYS_MEMORY_PAGE_SIZE_64K); CHECK("another kind of page", d && d != first); give(d);
      const uint32_t e = take(2 * MB); CHECK("the right one again", e == first); give(e); give(a); }
    /* A new block after a block that came back: behind the last one, not behind the old one. */
    { const uint32_t last = take(1 * MB), old = take(2 * MB), next = take(3 * MB);
      CHECK("the next new block", old == first && next >= last + 1 * MB); give(last); give(old); give(next); }
    /* A freed block of the container serves the main pool as well, and the accounts stay apart. */
    { const uint32_t a = take_from(0, 6 * MB, SYS_MEMORY_PAGE_SIZE_1M); CHECK("the main pool", a != 0 && left() == before - 6 * MB && g_sys_mem_containers[container - 1].used_size == 40 * MB); give(a); }

    /* More kinds of blocks than there are places in the list. */
    { int ok = 1; for (uint32_t i = 0; i < SYS_MEMORY_ALLOC_MAX + 200u && ok; i++) { const uint32_t a = take_from(0, 0x10000u * (1u + i % 7u), SYS_MEMORY_PAGE_SIZE_64K); ok = a != 0 && give(a); } CHECK("a long list", ok); }
    { uint32_t held[8]; int n = 0; while (n < 8 && (held[n] = take_from(0, 24 * MB, SYS_MEMORY_PAGE_SIZE_1M)) != 0) n++; CHECK("the end of the memory", n >= 6 && n < 8); while (n--) give(held[n]); }
    printf("%d failures\n", failed);
    return failed ? 1 : 0;
}
