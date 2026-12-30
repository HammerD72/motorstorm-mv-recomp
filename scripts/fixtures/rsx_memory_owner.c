/* Memory with a new owner (vm_memory_given) in frames of the complete backend.
 *
 * The old owner of a block has a deformation map with a CPU buffer, a level of
 * it and small pictures that only the GPU holds. Then the allocator of the
 * title hands the memory out again, and a game thread reports the old block.
 * The new owner writes its data as a vector store, an SPU or the painter of the
 * deformation map does: nobody hears of it. From then on no byte of an old
 * picture may come back, and no page of the block may keep the mark that sends
 * each access of it a slow way.
 *
 * Argument: the case.
 *   read, store, snapshot   a game thread reaches for the new data
 *   retire                  the pool of the targets gives places up
 *   size, same              a target of another or of the same size at the offset of an old one
 *   recorded                a draw to an old target is recorded when the report comes, and a primitive is open
 *   first                   that draw is the only one of its target, in a block without a page of its own
 *   small                   such a block, and the draw is submitted
 *   evicted                 of the old target only the marks are left
 *   published               a draw to an old target is in the FIFO when the report comes
 *   queue                   other threads load and store while a report waits: their requests do not wait with it
 *   busy                    the GPU has not passed the last frame of the old owner
 *   neighbour               live targets beside the block and into it keep pictures and marks
 *   edges                   the same at the very ends of a block of whole pages
 *   again                   the new owner makes targets at old offsets, and a game thread loads and stores
 *                           there while their first draws are only recorded; its map gets a CPU buffer
 *   copies                  the private copies of RSX_DEFORM_SHADOW=1 get the size of the next map
 *   depth                   a block that held nothing but depth buffers, between two live ones
 *   cube                    cube textures made of six targets, for more tracks than the list of cubes holds;
 *                           now and then the first face has left the pool before the report
 *   nothing                 a block without a target between live ones: nobody waits
 *   late                    the game thread that waits is the one that would end the frame
 *   prompt                  a queued store beside the recorded draws lets the whole picture land first */
#include "rsx_frame_bench.h"

#define DW 320u
#define DH 180u
#define ARGB8  8u                          /* colour formats of a target */
#define B8     9u
#define Z_NONE 0x07800000u                 /* the address of a depth buffer that no draw uses */

#define BLOCK   0x00A40000u                /* 3 MiB and a part of a page */
#define BLOCK_N 0x00300800u
#define INSIDE  0x00030000u                /* from here on no live target has a row in the block */
#define SIDE    1024u
#define MAP     (BLOCK + 0x00040000u)      /* the deformation map, SIDE x SIDE, one byte a texel */
#define LEVEL   (MAP + SIDE * SIDE)        /* its level 1 with the pitch of the map: drawn by the GPU only */
#define PICTURE (BLOCK + 0x00280080u)      /* 32 x 32, on no page boundary */
#define FIRST   (BLOCK + 0x00290080u)      /* 32 x 32: only two cases have a target here */
#define OVER    (BLOCK + 0x002FE800u)      /* 64 x 64: its last rows lie behind the block */
/* Targets that live on. */
#define BEFORE  (BLOCK - 0x00010000u)      /* 256 x 256: begins before the block and has 192 KiB in it */
#define BEHIND  (BLOCK + 0x00302000u)      /* 64 x 64: begins on the last page that OVER touches */
#define OTHER   0x01800000u                /* 64 x 64, far away */
#define OUT     0x01810000u                /* 64 x 64: what a texture unit gives */

static int g_failed;
#define CHECK(ok, ...) do { \
    if (!(ok)) { g_failed++; fprintf(stderr, "FAIL %d: ", __LINE__); fprintf(stderr, __VA_ARGS__); fputc('\n', stderr); } } while (0)

static u32 g_quad, g_corner;               /* the whole target; a 64th of its width and height at the upper left */
static const float k_quad[6][2] = { {-1,-1}, {1,-1}, {1,1}, {-1,-1}, {1,1}, {-1,1} };

static u8* at(u32 off) { return vm_base + LOCAL + off; }
static u32 word(u32 off) { const u8* p = at(off); return (u32)p[0] << 24 | (u32)p[1] << 16 | (u32)p[2] << 8 | p[3]; }
static u32 marks(u32 off, u32 bytes)
{
    u32 n = 0;
    for (u32 p = (LOCAL + off) >> 12; p <= (LOCAL + off + bytes - 1u) >> 12; p++) n += vm_read_sync_page(p) != 0;
    return n;
}
/* Data that somebody writes without a word to the renderer. */
static u8 fresh(u32 off) { return (u8)(off * 13u + (off >> 11) + 29u); }
static void write_fresh(u32 off, u32 bytes) { for (u32 i = 0; i < bytes; i++) at(off)[i] = fresh(off + i); }
static u32 not_fresh(u32 off, u32 bytes) { u32 n = 0; for (u32 i = 0; i < bytes; i++) n += at(off)[i] != fresh(off + i); return n; }

/* A picture of one colour. */
static void picture(u32 off, u32 w, u32 h, u32 fmt, u32 pitch, u32 argb) { target(off, w, h, fmt, 0, pitch, Z_NONE); clear(argb, 0, 0xF0u); }
/* The end of a frame. */
static void show(void) { picture(0, DW, DH, ARGB8, DW * 4u, 0xFF203040u); draw(g_quad, 6, FP_COL); bench_present(); }
/* The texel in the middle of what a texture unit gives for 64 x 64 texels of A8R8G8B8 at off. */
#define MIDDLE (32u * 256u + 32u * 4u)
static u32 sampled(u32 off)
{
    target(OUT, 64, 64, ARGB8, 0, 256, Z_NONE); texture(off, 64, 64, 0xA5u, 256, 0, 0); draw(g_quad, 6, FP_TEX);
    show(); cpu_surface_read(LOCAL + OUT, 4);
    return word(OUT + MIDDLE);
}

/* ---- the game thread; this thread is the renderer ---- */
static void (*g_does)(void);
static HANDLE g_thread;
static volatile LONG g_done;
static DWORD WINAPI game_thread(void* unused) { (void)unused; g_does(); InterlockedExchange(&g_done, 1); return 0; }
static void on_game_thread(void (*does)(void)) { g_done = 0; g_does = does; g_thread = CreateThread(NULL, 0, game_thread, NULL, 0, NULL); }
/* 1: the thread has ended. The renderer pumps meanwhile, or does nothing. */
static int ended(int pump)
{
    for (int i = 0; i < 250; i++) {
        if (pump) rsx_d3d12_backend_pump_messages();
        if (WaitForSingleObject(g_thread, 20) == WAIT_OBJECT_0) { CloseHandle(g_thread); return 1; }
    }
    return 0;
}
/* 1: its request is in the queue. Only the renderer takes it out. */
static int waits(void) { return s_cpu_surface_head != NULL; }
/* 0: the thread went on without a request. */
static int begins_to_wait(void)
{
    for (int i = 0; i < 10000 && !g_done; i++) { if (waits()) return 1; Sleep(1); }
    return 0;
}
static u32 queued(void)
{
    u32 n = 0;
    AcquireSRWLockShared(&s_cpu_surface_lock);
    for (const CpuSurfaceRequest* r = s_cpu_surface_head; r; r = r->next) n++;
    ReleaseSRWLockShared(&s_cpu_surface_lock);
    return n;
}
static void stop_clock(void) { bench_clock = (LONG64)bench_ticks(); }

static u32 g_block, g_bytes;
static void report(void) { vm_memory_given(LOCAL + g_block, g_bytes); }
static void begin_report(u32 off, u32 bytes) { g_block = off; g_bytes = bytes; on_game_thread(report); }
static void give(u32 off, u32 bytes) { begin_report(off, bytes); CHECK(ended(1), "the report does not end"); }

/* ---- the old and the new owner of the block ---- */
#define NEXT   (BLOCK + BLOCK_N)           /* the memory between the block and BEHIND has an owner of its own */
#define NEXT_N (BEHIND - NEXT)
#define NEW    (BLOCK + INSIDE)
#define NEW_N  (BLOCK_N - INSIDE)
static void old_frame(void)
{
    picture(MAP, SIDE, SIDE, B8, SIDE, 0xFF00005Au);
    picture(LEVEL, SIDE / 2, SIDE / 2, B8, SIDE, 0xFF000066u);
    picture(PICTURE, 32, 32, ARGB8, 128, 0xFF0A0B0Cu);
    picture(OVER, 64, 64, ARGB8, 256, 0xFF0D0E0Fu);
    picture(BEFORE, 256, 256, ARGB8, 1024, 0xFF101112u);
    picture(BEHIND, 64, 64, ARGB8, 256, 0xFF131415u);
    CHECK(rsx_deform_owned(MAP) && at(MAP)[0] == 0x5A, "the map has no CPU buffer");
    show();
    write_fresh(NEXT, NEXT_N);
}
/* The report has ended, and the game goes on with the memory. */
static void new_data(void)
{
    static const u32 old[] = { MAP, LEVEL, PICTURE, FIRST, OVER };
    for (u32 i = 0; i < sizeof old / sizeof old[0]; i++) CHECK(off_rt_find(old[i]) < 0, "an old target is left: %08X", old[i]);
    CHECK(!rsx_deform_owned(MAP), "the CPU buffer of the old map is left");
    CHECK(off_rt_find(BEFORE) >= 0 && off_rt_find(BEHIND) >= 0, "a live neighbour is gone");
    CHECK(marks(BEFORE, 0x40000u) == 64u, "%u of 64 pages of the live target before the block have a mark", marks(BEFORE, 0x40000u));
    CHECK(marks(BEHIND, 0x4000u) == 4u, "%u of 4 pages of the live target behind the block have a mark", marks(BEHIND, 0x4000u));
    CHECK(!marks(NEW, BEHIND - NEW), "%u pages keep a mark", marks(NEW, BEHIND - NEW));
    CHECK(!not_fresh(NEXT, NEXT_N), "%u bytes behind the block are those of an old picture", not_fresh(NEXT, NEXT_N));
    write_fresh(NEW, NEW_N);
}
static void change_owner(void) { old_frame(); give(BLOCK, BLOCK_N); new_data(); show(); }
static void still_fresh(u32 off, u32 bytes)
{
    show();
    CHECK(!not_fresh(off, bytes), "%u of %u bytes of the new owner are those of an old picture", not_fresh(off, bytes), bytes);
}

/* ---- the cases ---- */
static const u32 k_places[4] = { LOCAL + MAP + 64u, LOCAL + LEVEL, LOCAL + PICTURE, LOCAL + OVER };
static u32 g_word;
static void loads(void)
{
    for (u32 i = 0; i < 4; i++) vm_read_sync_dispatch(k_places[i], 8);   /* a client that saw a mark before it ended still asks */
    vm_cpu_read_sync(LOCAL + BEHIND, 4); g_word = word(BEHIND);
}
/* The renderer serves loads that were queued before. */
static void serve_loads(void) { for (u32 i = 0; i < 4; i++) cpu_surface_read(k_places[i], 8); }
static void case_read(void)
{
    change_owner();
    on_game_thread(loads); CHECK(ended(1), "a load does not end");
    CHECK(g_word == 0xFF131415u, "a load of the live target gives %08X", g_word);
    serve_loads();
    still_fresh(NEW, NEW_N);
}
static void stores(void)
{
    for (u32 i = 0; i < 4; i++) vm_write_sync_dispatch(k_places[i], 8);
    vm_cpu_write_sync(LOCAL + BEHIND + 8u, 4); memset(at(BEHIND + 8u), 0x77, 4);
}
static void case_store(void)
{
    change_owner();
    on_game_thread(stores); CHECK(ended(1), "a store does not end");
    for (u32 i = 0; i < 4; i++) cpu_surface_write(k_places[i], 8);
    cpu_surface_read(LOCAL + BEHIND, 4);
    CHECK(word(BEHIND) == 0xFF131415u, "beside the word stored into the live target is %08X", word(BEHIND));
    CHECK(word(BEHIND + 8u) == 0x77777777u, "the word stored into the live target is %08X", word(BEHIND + 8u));
    still_fresh(NEW, NEW_N);
}
static u8 g_copy[32];
static int g_result;
static void snapshots(void)
{
    const VmReadSnapshotRange r[2] = { { LOCAL + LEVEL, 16, 0 }, { LOCAL + PICTURE, 16, 16 } };
    g_result = vm_read_snapshot(r, 2, g_copy, sizeof g_copy);
}
static void case_snapshot(void)
{
    change_owner();
    on_game_thread(snapshots); CHECK(ended(1), "a snapshot does not end");
    CHECK(g_result == VM_READ_SNAPSHOT_OK, "no snapshot of the new data: %d", g_result);
    for (u32 i = 0; i < 32; i++) {
        const u32 off = i < 16 ? LEVEL + i : PICTURE + i - 16u;
        CHECK(g_copy[i] == fresh(off), "byte %u of the snapshot is %02X, not %02X", i, g_copy[i], fresh(off));
    }
    still_fresh(NEW, NEW_N);
}
static void case_retire(void)
{
    change_owner();
    for (int i = 0; i < s_d3d.off_rt_cap; i++)
        if (s_d3d.off_rt[i].res && s_d3d.off_rt[i].off != BEFORE && s_d3d.off_rt[i].off != BEHIND) cpu_surface_retire(&s_d3d.off_rt[i]);
    still_fresh(NEW, NEW_N);
}
/* The new owner draws one corner of its target: the other texels are the data that it wrote before. */
static void corner_target(u32 side)
{
    const u32 drawn = side / 64u;
    u32 lost = 0, old = 0;
    change_owner();
    target(LEVEL, side, side, B8, 0, SIDE, Z_NONE); draw(g_corner, 6, FP_COL);
    show(); cpu_surface_read(LOCAL + LEVEL, 8);
    for (u32 y = 0; y < side; y++) for (u32 x = 0; x < side; x++) {
        const u32 off = LEVEL + y * SIDE + x;
        if (x < drawn && y < drawn) lost += *at(off) != 0xFF; else old += *at(off) != fresh(off);
    }
    CHECK(!lost, "%u texels of the draw are lost", lost);
    CHECK(!old, "%u texels of the new target are those of an old picture", old);
}
static void case_size(void) { corner_target(SIDE / 4); }
static void case_same(void) { corner_target(SIDE / 2); }
static void case_recorded(void)
{
    old_frame();
    picture(PICTURE, 32, 32, ARGB8, 128, 0xFF161718u);
    m(NV4097_SET_BEGIN_END, 5);                          /* the FIFO ends inside of a primitive, so its end submits no draw */
    stop_clock();                                        /* and that end is enough for the report: no time passes */
    begin_report(BLOCK, BLOCK_N); CHECK(begins_to_wait(), "the report does not wait");
    CHECK(ended(1), "the report does not end");
    CHECK(!s_d3d.draw_count, "the report ends while a draw to an old target is recorded");
    m(NV4097_SET_BEGIN_END, 0);
    show(); new_data(); serve_loads();
    still_fresh(NEW, NEW_N);
}
#define SMALL   0x01000700u                /* a block that ends in the page behind its first one */
#define SMALL_N 0x00000B00u
#define IN_IT   (SMALL + 0x80u)            /* 16 x 16 */
static void small_block(int submit)
{
    picture(OTHER, 64, 64, ARGB8, 256, 0xFF161718u); show();   /* the first target of a run: from now on there are views */
    picture(IN_IT, 16, 16, ARGB8, 64, 0xFF191A1Bu);
    CHECK(s_d3d.draw_count, "the draw is not recorded");
    if (submit) show();
    give(SMALL, SMALL_N);
    write_fresh(SMALL, SMALL_N); show();
    CHECK(off_rt_find(IN_IT) < 0, "an old target is left: %08X", IN_IT);
    cpu_surface_read(LOCAL + IN_IT, 8);
    still_fresh(SMALL, SMALL_N);
}
static void case_small(void) { small_block(1); }
static void case_first(void)
{
    small_block(0);
    /* The same in the large block, which has other targets. */
    old_frame();
    picture(FIRST, 32, 32, ARGB8, 128, 0xFF1C1D1Eu);
    give(BLOCK, BLOCK_N); show(); new_data();
    cpu_surface_read(LOCAL + FIRST, 8);
    still_fresh(NEW, NEW_N);
}
static void case_evicted(void)
{
    picture(OTHER, 64, 64, ARGB8, 256, 0xFF1F2021u); show();
    wait_for_gpu_required(); off_rt_drop(off_rt_find(OTHER));
    CHECK(marks(OTHER, 0x4000u) == 4u, "the marks end without a report");
    give(OTHER, 0x4000u);
    CHECK(!marks(OTHER, 0x4000u), "%u pages keep a mark", marks(OTHER, 0x4000u));
}
static void case_published(void)
{
    old_frame();
    bench_fifo_busy = 1; stop_clock();
    begin_report(BLOCK, BLOCK_N); CHECK(begins_to_wait(), "the report does not wait");
    for (int i = 0; i < 3; i++) rsx_d3d12_backend_pump_messages();
    CHECK(waits(), "the report ends before the walker read every command");
    picture(OTHER, 64, 64, ARGB8, 256, 0xFF222324u);     /* one of them has nothing to do with the block */
    CHECK(waits(), "the report ends at a recorded draw");
    picture(PICTURE, 32, 32, ARGB8, 128, 0xFF252627u);   /* and this one is the last of the old owner */
    bench_fifo_busy = 0;
    CHECK(ended(1), "the report does not end");
    show(); new_data(); serve_loads();
    still_fresh(NEW, NEW_N);
}
static DWORD WINAPI also_loads(void* unused) { (void)unused; vm_cpu_read_sync(LOCAL + BEFORE, 4); g_word = word(BEFORE); return 0; }
static DWORD WINAPI also_stores(void* unused) { (void)unused; vm_cpu_write_sync(LOCAL + OTHER + 8u, 4); memset(at(OTHER + 8u), 0x77, 4); return 0; }
static void case_queue(void)
{
    HANDLE also[2];
    picture(OTHER, 64, 64, ARGB8, 256, 0xFF47484Au);
    old_frame();
    bench_fifo_busy = 1; stop_clock();
    begin_report(BLOCK, BLOCK_N); CHECK(begins_to_wait(), "the report does not wait");
    also[0] = CreateThread(NULL, 0, also_loads, NULL, 0, NULL); also[1] = CreateThread(NULL, 0, also_stores, NULL, 0, NULL);
    for (int i = 0; i < 10000 && queued() < 3u; i++) Sleep(1);
    CHECK(queued() == 3u, "%u requests wait, not 3", queued());
    for (int i = 0; i < 3; i++) rsx_d3d12_backend_pump_messages();
    CHECK(WaitForMultipleObjects(2, also, TRUE, 5000) == WAIT_OBJECT_0, "a load and a store behind the report do not end");
    CHECK(g_word == 0xFF101112u, "the load of the live target gives %08X", g_word);
    CHECK(queued() == 1u, "%u requests wait, not the report alone", queued());
    bench_fifo_busy = 0;
    CHECK(ended(1), "the report does not end");
    show(); new_data(); serve_loads(); cpu_surface_read(LOCAL + OTHER, 4);
    CHECK(word(OTHER) == 0xFF47484Au && word(OTHER + 8u) == 0x77777777u, "the store left %08X %08X", word(OTHER), word(OTHER + 8u));
    still_fresh(NEW, NEW_N);
}
/* The queue of the GPU stands still, as if it had a frame of the old owner left. It goes on when the renderer begins to
 * wait for it, or when the report has ended without a wait. */
static ID3D12Fence* g_gate;
static volatile LONG g_waited;
static u64 g_signals;
static u64 signals(void) { return *(volatile u64*)&s_d3d.fence_values[s_d3d.frame_index]; }
static DWORD WINAPI open_gate(void* unused)
{
    (void)unused;
    while (!g_done && signals() == g_signals) Sleep(1);
    if (!g_done) InterlockedExchange(&g_waited, 1);
    g_gate->lpVtbl->Signal(g_gate, 1);
    return 0;
}
static void case_busy(void)
{
    HANDLE opener;
    old_frame();
    CHECK(SUCCEEDED(s_d3d.device->lpVtbl->CreateFence(s_d3d.device, 0, D3D12_FENCE_FLAG_NONE, &IID_ID3D12Fence, (void**)&g_gate)) &&
          SUCCEEDED(s_d3d.cmd_queue->lpVtbl->Wait(s_d3d.cmd_queue, g_gate, 1)), "the GPU does not stop");
    g_signals = signals();
    begin_report(BLOCK, BLOCK_N);
    opener = CreateThread(NULL, 0, open_gate, NULL, 0, NULL);
    CHECK(ended(1), "the report does not end");
    CHECK(g_waited, "the old targets go before the GPU has passed their last frame");
    WaitForSingleObject(opener, 5000);
    show(); new_data(); serve_loads();
    still_fresh(NEW, NEW_N);
}
#define ROWS_IN (BEFORE + 0x00020000u)     /* a row of BEFORE inside of the block */
static u32 g_words[3];
static void loads_beside(void)
{
    vm_cpu_read_sync(LOCAL + ROWS_IN, 4); g_words[0] = word(BEFORE); g_words[1] = word(ROWS_IN);
    vm_cpu_read_sync(LOCAL + BEHIND, 4); g_words[2] = word(BEHIND);
}
static void case_neighbour(void)
{
    change_owner();
    memset(at(ROWS_IN), 0xEE, 4); memset(at(BEHIND), 0xEE, 4);
    on_game_thread(loads_beside); CHECK(ended(1), "a load does not end");
    CHECK(g_words[0] == 0xFF101112u && g_words[1] == 0xFF101112u, "the live target before the block gives %08X %08X", g_words[0], g_words[1]);
    CHECK(g_words[2] == 0xFF131415u, "the live target behind the block gives %08X", g_words[2]);
    still_fresh(NEW, NEW_N);
}
#define EDGES   0x01100000u                /* whole pages. A picture of 32 x 32 fills a page. */
#define EDGES_N 0x00010000u
static void case_edges(void)
{
    static const u32 places[4] = { EDGES - 0x1000u, EDGES, EDGES + EDGES_N - 0x1000u, EDGES + EDGES_N };   /* live, old, old, live */
    for (u32 i = 0; i < 4; i++) picture(places[i], 32, 32, ARGB8, 128, 0xFF4E4F50u + i);
    show(); give(EDGES, EDGES_N); write_fresh(EDGES, EDGES_N);
    for (u32 i = 0; i < 4; i++) {
        const u32 live = i == 0 || i == 3;
        CHECK((off_rt_find(places[i]) >= 0) == (int)live, "target %u of 4 is %s", i, live ? "gone, but it lives" : "left, but it is old");
        CHECK(marks(places[i], 0x1000u) == live, "the page of target %u of 4 has %u marks", i, marks(places[i], 0x1000u));
        cpu_surface_read(LOCAL + places[i], 4);
        if (live) CHECK(word(places[i]) == 0xFF4E4F50u + i, "live target %u of 4 gives %08X", i, word(places[i]));
    }
    still_fresh(EDGES, EDGES_N);
}
static void load_again(void) { vm_cpu_read_sync(LOCAL + PICTURE, 4); g_word = word(PICTURE); }
static void store_again(void) { vm_cpu_write_sync(LOCAL + FIRST + 8u, 4); memset(at(FIRST + 8u), 0x77, 4); }
#define SECOND  (BLOCK + 0x002A0080u)      /* 32 x 32: the second colour target of a draw */
static void load_second(void) { vm_cpu_read_sync(LOCAL + SECOND, 4); g_word = word(SECOND); }
static void case_again(void)
{
    picture(FIRST, 32, 32, ARGB8, 128, 0xFF28292Au);
    old_frame(); give(BLOCK, BLOCK_N); new_data();
    picture(PICTURE, 32, 32, ARGB8, 128, 0xFF2B2C2Du);
    CHECK(marks(PICTURE, 0x1000u) == 2u, "a target has no mark while its draw is recorded");
    on_game_thread(load_again); CHECK(begins_to_wait(), "a load does not wait for the recorded draw");
    CHECK(ended(1) && g_word == 0xFF2B2C2Du, "the load gives %08X", g_word);
    picture(FIRST, 32, 32, ARGB8, 128, 0xFF2E2F30u);
    on_game_thread(store_again); CHECK(begins_to_wait(), "a store does not wait for the recorded draw");
    CHECK(ended(1), "a store does not end");
    show(); cpu_surface_read(LOCAL + FIRST, 4);
    CHECK(word(FIRST) == 0xFF2E2F30u, "beside the stored word is %08X", word(FIRST));
    CHECK(word(FIRST + 8u) == 0x77777777u, "the stored word is %08X", word(FIRST + 8u));
    target(PICTURE, 32, 32, ARGB8, 0, 128, Z_NONE);
    m(NV4097_SET_CONTEXT_DMA_COLOR_B, CELL_GCM_CONTEXT_DMA_MEMORY_FRAME_BUFFER); m(NV4097_SET_SURFACE_COLOR_BOFFSET, SECOND);
    m(NV4097_SET_SURFACE_PITCH_B, 128); m(NV4097_SET_SURFACE_COLOR_TARGET, CELL_GCM_SURFACE_TARGET_MRT1); clear(0xFF515253u, 0, 0xF0u);
    CHECK(marks(SECOND, 0x1000u) == 2u, "a second colour target has no mark while its draw is recorded");
    on_game_thread(load_second); CHECK(begins_to_wait(), "a load of a second colour target does not wait for the recorded draw");
    CHECK(ended(1) && g_word == 0xFF515253u, "the load of a second colour target gives %08X", g_word);
    picture(MAP, SIDE, SIDE, B8, SIDE, 0xFF000033u);
    CHECK(rsx_deform_owned(MAP) && at(MAP)[0] == 0x33 && at(MAP)[SIDE * SIDE - 1u] == 0x33, "the next map has no CPU buffer");
}
static void case_copies(void)
{
    const RsxDeformSurface* const map = &s_deform_surface[0];
    picture(MAP, SIDE, SIDE, B8, SIDE, 0xFF00005Au); show();
    const u8* const copy = map->ops[0];
    CHECK(copy != NULL, "the map has no private copy");
    give(MAP, SIDE * SIDE);
    picture(MAP, SIDE / 2, SIDE / 2, B8, SIDE / 2, 0xFF000033u);
    CHECK(map->ops[0] != copy && map->retired[0] == copy, "the next map has the copies of the old one");
    show();
}
#define DEEP   0x01400000u                 /* a block with two depth buffers of 64 x 64 */
#define DEEP_N 0x00010000u
static void case_depth(void)
{
    /* The title reads the words of a depth buffer as a colour (RSX_DEPTH_ALIAS=1). */
    static const u32 zeta[4] = { DEEP - 0x4000u, DEEP, DEEP + 0x8000u, DEEP + DEEP_N };   /* live, old, old, live */
    static const u32 deep[4] = { 0x12345678u, 0x11223344u, 0x10203040u, 0x0F1E2D3Cu };    /* small, so a float is exact */
    for (u32 i = 0; i < 4; i++) { target(OTHER, 64, 64, ARGB8, 0, 256, zeta[i]); clear(0xFF313233u, deep[i], 0xF3u); }
    show();
    for (u32 i = 0; i < 4; i++) {
        const u32 seen = sampled(zeta[i]);
        CHECK(seen == deep[i], "the texture unit gives %08X for depth buffer %u", seen, i);
    }
    CHECK(!marks(DEEP, DEEP_N), "a depth buffer has a mark: the case proves nothing");
    give(DEEP, DEEP_N);
    write_fresh(DEEP, DEEP_N);
    for (u32 i = 0; i < 4; i++) {
        const u32 seen = sampled(zeta[i]), want = i == 0 || i == 3 ? deep[i] : word(zeta[i] + MIDDLE);
        CHECK(seen == want, "after the report the texture unit gives %08X for depth buffer %u, not %08X", seen, i, want);
    }
    /* The next block goes too. It holds nothing but the depth buffer at its first byte. */
    give(zeta[3], 0x4000u); write_fresh(zeta[3], 0x4000u);
    const u32 last = sampled(zeta[3]);
    CHECK(last == word(zeta[3] + MIDDLE), "a block with one depth buffer: the texture unit gives %08X", last);
    still_fresh(DEEP, DEEP_N);
}
#define CUBES   6u                         /* of one track, 32 x 32 a face */
#define TRACKS  12u
#define FACE_N  0x1000u
#define FACE_AT(t, c, f) (0x02000000u + (((t) * CUBES + (c)) * 6u + (f)) * FACE_N)
static u32 g_faces[CUBES];                 /* a row of six small quads for each cube, one for each face */
static u32 face_colour(u32 t, u32 c, u32 f) { return 0xFF000000u | (0x10u + t) << 16 | (0x20u + c) << 8 | (0x40u + f); }
/* What a texture unit gives for the cubes of a track. `flip`: the bits that the colours have different now. */
static void show_cubes(u32 t, u32 flip, const char* when)
{
    target(OUT, 64, 64, ARGB8, 0, 256, Z_NONE);
    for (u32 c = 0; c < CUBES; c++) { texture(FACE_AT(t, c, 0), 32, 32, 0x85u, 0, 0, 1); draw(g_faces[c], 36, FP_TEX); }
    show(); cpu_surface_read(LOCAL + OUT, 4);
    for (u32 c = 0; c < CUBES; c++) for (u32 f = 0; f < 6; f++) {
        const u32 seen = word(OUT + (c * 8u + 4u) * 256u + (f * 8u + 4u) * 4u), want = face_colour(t, c, f) ^ flip;
        CHECK(seen == want, "track %u%s: face %u of cube %u gives %08X, not %08X", t, when, f, c, seen, want);
    }
}
static void case_cube(void)
{
    static const float dir[6][3] = { {1,0,0}, {-1,0,0}, {0,1,0}, {0,-1,0}, {0,0,1}, {0,0,-1} };
    for (u32 c = 0; c < CUBES; c++) {
        V v[36];
        for (u32 i = 0; i < 36; i++) {
            const u32 f = i / 6u, right = k_quad[i % 6u][0] > 0, down = k_quad[i % 6u][1] < 0;
            const float x = (float)((f + right) * 8u) / 32.0f - 1.0f, y = 1.0f - (float)((c + down) * 8u) / 32.0f;
            v[i] = (V){ { x, y, 0, 1 }, { 1, 1, 1, 1 }, { dir[f][0], dir[f][1], dir[f][2], 1 } };
        }
        g_faces[c] = mesh(v, 36);
    }
    for (u32 t = 0; t < TRACKS; t++) {
        for (u32 c = 0; c < CUBES; c++) for (u32 f = 0; f < 6; f++) picture(FACE_AT(t, c, f), 32, 32, ARGB8, 128, face_colour(t, c, f));
        show_cubes(t, 0, "");
        /* On each second track the first faces have left the pool before the report, as after a crowded batch. */
        if (t & 1u) { wait_for_gpu_required(); for (u32 c = 0; c < CUBES; c++) off_rt_drop(off_rt_find(FACE_AT(t, c, 0))); }
        give(FACE_AT(t, 0, 0), CUBES * 6u * FACE_N);
        CHECK(!s_rt_cube_n, "track %u: %d places of the list hold an old cube", t, s_rt_cube_n);
        if (t > 1u) continue;
        /* The next owner has cubes of its own there, which the CPU wrote. */
        for (u32 c = 0; c < CUBES; c++) for (u32 f = 0; f < 6; f++)
            for (u32 i = 0; i < FACE_N; i += 4) be32(LOCAL + FACE_AT(t, c, f) + i, ~face_colour(t, c, f));
        show_cubes(t, 0xFFFFFFFFu, " after the report");
    }
}
#define FREE   0x01200800u                 /* begins and ends in the middle of a page that a live target has too */
#define FREE_N 0x00010000u
static void case_nothing(void)
{
    picture(FREE - 0x1000u, 32, 32, ARGB8, 128, 0xFF343536u);
    picture(FREE + FREE_N, 32, 32, ARGB8, 128, 0xFF373839u); show();
    picture(OTHER, 64, 64, ARGB8, 256, 0xFF3A3B3Cu);
    begin_report(FREE, FREE_N);
    CHECK(ended(0), "the report of a block without a target waits for the renderer");
    CHECK(marks(FREE - 0x1000u, 0x1000u) == 2u && marks(FREE + FREE_N, 0x1000u) == 2u, "a live neighbour has no mark");
    vm_memory_given(LOCAL + OTHER, 0x4000u);             /* the renderer itself: a wait would never end */
}
static void case_late(void)
{
    old_frame();
    picture(OTHER, 64, 64, ARGB8, 256, 0xFF3D3E3Fu);     /* the frame has begun, */
    bench_fifo_busy = 1; stop_clock();                   /* and its command list never ends */
    begin_report(BLOCK, BLOCK_N); CHECK(begins_to_wait(), "the report does not wait");
    for (int i = 0; i < 3; i++) rsx_d3d12_backend_pump_messages();
    CHECK(waits(), "the report ends before the walker read every command");
    bench_clock += CPU_SURFACE_GIVEN_MS;
    CHECK(ended(1), "the report waits for a frame that the game thread cannot end");
    show(); new_data();
}
/* A snapshot of another thread waits for the end of the FIFO, and the report comes behind it. */
static DWORD WINAPI also_copies(void* unused)
{
    (void)unused;
    const VmReadSnapshotRange r = { LOCAL + OTHER, 16, 0 };
    g_result = vm_read_snapshot(&r, 1, g_copy, 16);
    return 0;
}
static void case_behind(void)
{
    HANDLE also;
    old_frame();
    picture(OTHER, 64, 64, ARGB8, 256, 0xFF525354u);
    bench_fifo_busy = 1; stop_clock();
    also = CreateThread(NULL, 0, also_copies, NULL, 0, NULL);
    for (int i = 0; i < 10000 && queued() < 1u; i++) Sleep(1);
    begin_report(BLOCK, BLOCK_N);
    for (int i = 0; i < 10000 && queued() < 2u; i++) Sleep(1);
    for (int i = 0; i < 3; i++) rsx_d3d12_backend_pump_messages();
    CHECK(queued() == 2u, "%u requests wait before the time of the report is over, not 2", queued());
    bench_clock += CPU_SURFACE_GIVEN_MS;
    CHECK(ended(1), "the report waits for the snapshot in front of it");
    CHECK(queued() == 1u, "%u requests wait, not the snapshot alone", queued());
    bench_fifo_busy = 0;
    for (int i = 0; i < 250 && WaitForSingleObject(also, 20) != WAIT_OBJECT_0; i++) rsx_d3d12_backend_pump_messages();
    CHECK(g_result == VM_READ_SNAPSHOT_OK && g_copy[0] == 0xFFu && g_copy[1] == 0x52u, "the snapshot does not end, or has old bytes");
    show(); new_data();
}
/* The pump looks for the requests that need a recorded draw, ends the batch for them, and serves the queue. These come
 * between the two. */
static void between(DWORD (WINAPI *client)(void*))
{
    cpu_surface_flush_recorded(1);
    const HANDLE also = CreateThread(NULL, 0, client, NULL, 0, NULL);
    for (int i = 0; i < 10000 && !waits(); i++) Sleep(1);
    cpu_surface_service(0);
    CHECK(waits(), "an access is served while a draw to its picture is only recorded");
    for (int i = 0; i < 250 && WaitForSingleObject(also, 20) != WAIT_OBJECT_0; i++) rsx_d3d12_backend_pump_messages();
    CHECK(!waits(), "an access does not end");
}
static DWORD WINAPI other_loads(void* unused) { (void)unused; vm_cpu_read_sync(LOCAL + OTHER, 4); g_word = word(OTHER); return 0; }
static void case_between(void)
{
    picture(OTHER, 64, 64, ARGB8, 256, 0xFF555657u); show(); cpu_surface_read(LOCAL + OTHER, 4);
    picture(OTHER, 64, 64, ARGB8, 256, 0xFF58595Au);
    between(other_loads);
    CHECK(g_word == 0xFF58595Au, "the load gives %08X", g_word);
    show(); picture(OTHER, 64, 64, ARGB8, 256, 0xFF5B5C5Du);
    between(also_stores);
    show(); cpu_surface_read(LOCAL + OTHER, 4);
    CHECK(word(OTHER) == 0xFF5B5C5Du && word(OTHER + 8u) == 0x77777777u, "the store left %08X %08X", word(OTHER), word(OTHER + 8u));
}
static void store_other(void) { vm_cpu_write_sync(LOCAL + OTHER + 8u, 4); memset(at(OTHER + 8u), 0x77, 4); }
static void case_prompt(void)
{
    /* OTHER is on the list of RSX_CPU_SURFACE_STALE: a load can keep an older picture, a store never. */
    picture(OTHER, 64, 64, ARGB8, 256, 0xFF404142u); show();
    cpu_surface_read(LOCAL + OTHER, 4);
    CHECK(word(OTHER) == 0xFF404142u, "the first picture does not land");
    picture(OTHER, 64, 64, ARGB8, 256, 0xFF434445u); show();
    CHECK(word(OTHER) == 0xFF404142u, "the second picture lands before the store");
    on_game_thread(store_other); CHECK(begins_to_wait(), "a store over a picture does not wait");
    picture(PICTURE, 32, 32, ARGB8, 128, 0xFF464748u);   /* a recorded draw beside it: the renderer serves the store now */
    CHECK(ended(0), "the store waits for the end of the frame");
    CHECK(word(OTHER) == 0xFF434445u, "beside the stored word is an older picture: %08X", word(OTHER));
    show(); show();
    CHECK(word(OTHER + 8u) == 0x77777777u, "the store is lost under the picture: %08X", word(OTHER + 8u));
}

static void hex_switch(const char* name, u32 offset) { char text[16]; snprintf(text, sizeof text, "%X", offset); _putenv_s(name, text); }
static void no_pages(unsigned first, unsigned last) { (void)first; (void)last; }
static void no_page(unsigned first) { (void)first; }

int main(int argc, char** argv)
{
    static const struct { const char* name; void (*run)(void); } cases[] = {
        { "read", case_read }, { "store", case_store }, { "snapshot", case_snapshot }, { "retire", case_retire },
        { "size", case_size }, { "same", case_same }, { "recorded", case_recorded }, { "first", case_first },
        { "small", case_small }, { "evicted", case_evicted }, { "published", case_published }, { "queue", case_queue },
        { "busy", case_busy }, { "neighbour", case_neighbour }, { "edges", case_edges },
        { "again", case_again }, { "copies", case_copies }, { "depth", case_depth }, { "cube", case_cube },
        { "nothing", case_nothing }, { "late", case_late }, { "behind", case_behind }, { "between", case_between },
        { "prompt", case_prompt } };
    const unsigned count = sizeof cases / sizeof cases[0];
    unsigned it = 0;
    V v[6];
    while (it < count && (argc < 2 || strcmp(argv[1], cases[it].name))) it++;
    if (it == count) return 5;
    /* The switches that hold offsets of this file. */
    hex_switch("RSX_DEFORM_TARGETS", MAP); _putenv_s("RSX_DEFORM_BUFFER", "1");
    if (cases[it].run == case_prompt) hex_switch("RSX_CPU_SURFACE_STALE", OTHER);
    if (getenv("RSX_CPU_SURFACE_FAST")) hex_switch("RSX_CPU_SURFACE_PREFETCH", PICTURE);
    /* The fast memory path of the PPU has these two hooks (ppu_fm_arm). Only with them the memo of the marks skips a
     * second mark of each range. */
    vm_read_sync_set_mark_hook(no_pages); vm_read_sync_set_edge_hook(no_page);
    bench_start(DW, DH);
    for (int i = 0; i < 6; i++) {
        const float x = k_quad[i][0], y = k_quad[i][1];
        v[i] = (V){ { x, y, 0, 1 }, { 1, 1, 1, 1 }, { x * .5f + .5f, .5f - y * .5f, 0, 1 } };
    }
    g_quad = mesh(v, 6);
    for (int i = 0; i < 6; i++) { v[i].p[0] = k_quad[i][0] < 0 ? -1 : -1 + 1.0f / 32; v[i].p[1] = k_quad[i][1] < 0 ? 1 - 1.0f / 32 : 1; }
    g_corner = mesh(v, 6);
    show();
    cases[it].run();
    fprintf(stderr, "%s %s\n", g_failed ? "failed" : "PASS", cases[it].name);
    return g_failed != 0;
}
