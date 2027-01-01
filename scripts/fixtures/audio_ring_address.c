/* The production allocator (sys_memory.c), address translation of the SPUs (spu_ea_alias.c) and cellAudioPortOpen, cut
 * out of cellAudio.c. Built and run by scripts/check_audio_ring_address.py. */
#include "sys_memory.h"
#include "cellAudio.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
uint8_t* vm_base;
uint32_t ppu_vm_size;
uint32_t ppu_hle_inject_base;
uint32_t sysmem_spu_alias_fixup(uint32_t ea);
int sysmem_alias_own(uint32_t addr, uint32_t size);
static int failed;
#define CHECK(name, ...) do { if (!(__VA_ARGS__)) { failed++; printf("FAIL %s: line %d: %s\n", name, __LINE__, #__VA_ARGS__); } } while (0)
static uint64_t read_be(uint32_t ea, int bytes) { const uint8_t* p = (const uint8_t*)vm_to_host(ea); uint64_t v = 0; while (bytes--) v = v << 8 | *p++; return v; }
static void write_be(uint32_t ea, uint64_t v, int bytes) { uint8_t* p = (uint8_t*)vm_to_host(ea); for (int i = bytes - 1; i >= 0; i--) { p[i] = (uint8_t)v; v >>= 8; } }
#define vm_read64(ea) read_be(ea, 8)
#define vm_write64(ea, v) write_be(ea, v, 8)
#define vm_write32(ea, v) write_be(ea, v, 4)
#define mutex_lock(m) ((void)(m))
#define mutex_unlock(m) ((void)(m))
static int s_audio_initialized = 1, s_audio_mutex;
@SLOT@
static AudioPortSlot s_ports[CELL_AUDIO_PORT_MAX];
@OPEN@

enum { PARAM = 0x20000, ANSWER = 0x20100, RING = 0x58000000, RING_BYTES = 8 * 256 * 8 * 4, KEPT = 0x200000 };
static int open_port(void)
{
    write_be(PARAM, 8, 8); write_be(PARAM + 8, 8, 8);   /* 8 channels, 8 blocks */
    return cellAudioPortOpen((const CellAudioPortParam*)(uintptr_t)PARAM, (u32*)(uintptr_t)ANSWER) == CELL_OK;
}
static uint32_t allocate(uint32_t from, uint32_t size)   /* the next block of the title, from this address on */
{
    ppu_context c;
    memset(&c, 0, sizeof c);
    c.gpr[3] = size; c.gpr[4] = SYS_MEMORY_PAGE_SIZE_1M; c.gpr[5] = ANSWER;
    g_sys_mem_bump_ptr = from;
    return (uint32_t)sys_memory_allocate(&c) == CELL_OK ? (uint32_t)read_be(ANSWER, 4) : 0;
}
/* No block of the title lies on the buffer of a port. One may end at it, and one may begin behind it. */
static int blocks(void)
{
    CHECK("the first port", open_port());
    CHECK("a block that ends at the port", allocate(RING - 0x100000u, 0x100000u) == RING - 0x100000u);
    CHECK("a block behind the port", allocate(RING + KEPT, 0x100000u) == RING + KEPT);
    CHECK("no block at the port", allocate(RING, 0x100000u) >= RING + KEPT);
    CHECK("no block over its start", allocate(RING - 0x200000u, 0x600000u) >= RING + KEPT);
    CHECK("no block over its end", allocate(RING + 0x100000u, 0x200000u) >= RING + KEPT);
    CHECK("no block around it", allocate(RING - 0x100000u, 0x400000u) >= RING + KEPT);
    printf("%d failures, no block on a port\n", failed);
    return failed ? 1 : 0;
}
int main(int argc, char** argv)
{
    static uint8_t block[8192], title[RING_BYTES];
    (void)argv;
    if (vm_init() != CELL_OK) return 2;
    lv2_syscall_table table;
    memset(&table, 0, sizeof table);
    sys_memory_init(&table);
    if (argc > 1) return blocks();

    CHECK("the first port", open_port() && read_be(ANSWER, 4) == 0 && s_ports[0].port_addr == RING);
    /* The layout of a race in which the sound was lost: a block of 6 MB from 0x52F00000 on. */
    CHECK("the block of the title", allocate(0x52F00000u, 0x600000u) == 0x52F00000u);
    memset(vm_to_host(0x53000000u), 0x5A, RING_BYTES);
    memset(title, 0x5A, sizeof title);
    for (uint32_t i = 0; i < 8; i++) {   /* what an SPU does with a finished block of sound */
        memset(block, 0x10 + (int)i, sizeof block);
        memcpy(vm_to_host(sysmem_spu_alias_fixup(RING + i * sizeof block)), block, sizeof block);
        CHECK("the sound arrives", !memcmp(vm_to_host(RING + i * sizeof block), block, sizeof block));
    }
    CHECK("the memory of the title stays", !memcmp(vm_to_host(0x53000000u), title, sizeof title));
    CHECK("the last byte", sysmem_spu_alias_fixup(RING + KEPT - 1u) == RING + KEPT - 1u);
    CHECK("the read position", sysmem_spu_alias_fixup(RING + 0x100000u) == RING + 0x100000u);
    /* The other addresses 0x05000000 above the block are still the block. */
    CHECK("the image before the port", sysmem_spu_alias_fixup(RING - 1u) == 0x52FFFFFFu && sysmem_spu_alias_fixup(0x57F00000u) == 0x52F00000u);
    CHECK("the image behind the port", sysmem_spu_alias_fixup(RING + KEPT) == 0x53200000u);

    /* A title that opens and closes its port again and again. */
    for (int i = 0; i < 100; i++) { s_ports[0].in_use = 0; CHECK("opened again", open_port() && s_ports[0].port_addr == RING); }
    CHECK("a second port", open_port() && s_ports[1].port_addr == RING + KEPT && sysmem_spu_alias_fixup(RING + KEPT) == RING + KEPT);

    CHECK("nothing to record", !sysmem_alias_own(0x59000000u, 0) && !sysmem_alias_own(0xFFFF0000u, 0x20000u));
    CHECK("inside of the window", !sysmem_alias_own(0x4FF00000u, 0x100000u));
    { int n = 0; while (n < 64 && sysmem_alias_own(0x5A000000u + 0x10000u * (uint32_t)n, 0x10000u)) n++;
      CHECK("a full table tells it", n == 14);
      s_ports[2].in_use = 0; CHECK("no port without a record", !open_port() && !s_ports[2].in_use); }
    printf("%d failures, the sound stays in the ring\n", failed);
    return failed ? 1 : 0;
}
