// Authored blocks for src/motorstorm/graphics_memory.cpp. No game data.
// argv[1] = on: the hook reports each old block that a new one meets. off (MS_MEMORY_GIVEN=0): it reports none.
// argv[2], argv[3]: how many milliseconds a second thread gets to come in while the first one is held in the allocator,
// and in a report. A CHECK that fails prints its name, which scripts/check_graphics_memory.py reads, and ends the program.
#include "ppu_recomp.h"
#include "ps3emu/guest_read_sync.h"

#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <thread>
#include <vector>

void motorstorm_allocate_region(ppu_context*);

[[noreturn]] static void fail(const char* name, int line, const char* text) {
    std::printf("FAILED %s, line %d: %s\n", name, line, text);
    std::fflush(stdout);
    std::_Exit(1);   // from any thread, and another one can be held
}
#define CHECK(name, ...) do { if (!(__VA_ARGS__)) fail(name, __LINE__, #__VA_ARGS__); } while (0)

static std::vector<std::uint8_t> memory(0x1000);
std::uint8_t* vm_base = memory.data();
static void put32(std::uint32_t at, std::uint32_t v) {
    std::uint8_t* p = vm_base + at;
    p[0] = std::uint8_t(v >> 24); p[1] = std::uint8_t(v >> 16); p[2] = std::uint8_t(v >> 8); p[3] = std::uint8_t(v);
}
std::uint32_t vm_read32(std::uint64_t at) {
    CHECK("reads of the hook", at + 4 <= memory.size());
    const std::uint8_t* p = vm_base + at;
    return std::uint32_t(p[0]) << 24 | std::uint32_t(p[1]) << 16 | std::uint32_t(p[2]) << 8 | p[3];
}

// Video and main memory have the same RSX offsets. The renderer works with addresses.
static const std::uint32_t kVideo = 0xC0000000u, kMain = 0x40000000u, kUnmapped = 0x0F000000u;
extern "C" std::uint32_t cellGcmResolveLocated(int local, std::uint32_t offset) {
    if (!local && offset == kUnmapped) return 0xFFFFFFFFu;
    return (local ? kVideo : kMain) + offset;
}

struct Block {
    std::uint32_t begin, bytes;
    bool operator==(const Block& other) const { return begin == other.begin && bytes == other.bytes; }
};
using Blocks = std::vector<Block>;
// What the last call of a thread did.
struct Call {
    int originals;
    ppu_context asked, left;   // the registers when the original began and when it ended
    Blocks reports;
};
static thread_local Call call;

// The first thread that comes to `hold` stops there. No other one may come in meanwhile: the allocator has no lock, and
// while the renderer still works on an old block nobody may get a part of its memory.
enum Place { kNowhere, kAllocator, kReport };
static std::mutex gate;
static std::condition_variable changed;
static Place hold = kNowhere, held = kNowhere;
static void enter(Place place) {
    std::unique_lock<std::mutex> lock(gate);
    CHECK("one thread in the allocator", held != kAllocator);
    CHECK("one thread during a report", held != kReport);
    if (place != hold) return;
    hold = kNowhere;
    held = place;
    changed.notify_all();
    changed.wait(lock, [] { return held == kNowhere; });
}

// What AllocateRegion does for its caller: r3 is the list of the free regions. One of them gets the type (r6) and the
// size (r5) and comes back in r3, or 0 when nothing is free. The other registers of the call do not stay.
void game_original_allocate_region(ppu_context* context) {
    enter(kAllocator);
    CHECK("original runs once", ++call.originals == 1);
    call.asked = *context;
    const std::uint32_t region = vm_read32(context->gpr[3]);
    if (region) {
        put32(region, std::uint32_t(context->gpr[6]) | vm_read32(region));
        put32(region + 4, std::uint32_t(context->gpr[5]));
    }
    for (int r = 4; r <= 12; ++r) context->gpr[r] = 0;
    context->gpr[3] = region;
    call.left = *context;
}
void vm_memory_given(std::uint32_t address, std::uint32_t bytes) {
    enter(kReport);
    call.reports.push_back({address, bytes});
}

static bool same(const ppu_context& a, const ppu_context& b) { return !std::memcmp(a.gpr, b.gpr, sizeof a.gpr); }
// The game asks for a block. The region that is free begins at `offset`; region 0: nothing is free. Returns the old
// blocks that the hook reported before the game got the new one.
static const std::uint32_t kRegion = 0x100, kOtherRegion = 0x200;
static Blocks take(unsigned type, std::uint32_t offset, std::uint32_t bytes, std::uint32_t region = kRegion) {
    const std::uint32_t list = region + 0x10;
    put32(list, region);
    if (region) put32(region, offset);
    ppu_context context{};
    for (unsigned r = 0; r < 32; ++r) context.gpr[r] = 0x0101010101010101u * r;
    context.gpr[3] = list;
    context.gpr[5] = bytes;
    context.gpr[6] = std::uint64_t(std::int64_t(std::int32_t(type << 29)));   // lis fills the upper half with the sign
    const ppu_context before = context;
    call = Call{};
    motorstorm_allocate_region(&context);
    CHECK("original runs once", call.originals == 1);
    CHECK("registers", same(call.asked, before) && same(context, call.left));
    return call.reports;
}

static void turn(const char* value) {   // the switch, in this process
#ifdef _WIN32
    _putenv_s("MS_MEMORY_GIVEN", value);
#else
    setenv("MS_MEMORY_GIVEN", value, 1);
#endif
}

// Two threads take the two halves of an old block. The first one is held at `place` while the second one asks.
static void two_threads(Place place, std::uint32_t at, std::chrono::milliseconds patience) {
    CHECK("first block", take(1, at, 0x2000).empty());
    hold = place;
    Blocks first, second;
    bool asks = false;
    std::thread one([&] { first = take(1, at, 0x1000); });
    std::unique_lock<std::mutex> lock(gate);
    CHECK("thread to hold", changed.wait_for(lock, std::chrono::seconds(60), [] { return held != kNowhere; }));
    std::thread other([&] {
        { const std::lock_guard<std::mutex> look(gate); asks = true; }
        changed.notify_all();
        second = take(1, at + 0x1000, 0x1000, kOtherRegion);
    });
    changed.wait(lock, [&] { return asks; });
    lock.unlock();
    std::this_thread::sleep_for(patience);   // enter() ends the program when the second one comes in
    lock.lock();
    held = kNowhere;
    lock.unlock();
    changed.notify_all();
    one.join();
    other.join();
    CHECK("one report for both halves", first == Blocks{{kVideo + at, 0x2000}} && second.empty());
    CHECK("one report for both halves", take(1, at, 0x2000) == Blocks{{kVideo + at, 0x1000}, {kVideo + at + 0x1000, 0x1000}});
}

int main(int argc, char** argv) {
    const bool on = argc > 1 && !std::strcmp(argv[1], "on");
    const auto patience = [&](int i) { return std::chrono::milliseconds(argc > i ? std::atoi(argv[i]) : 0); };
    const Blocks none;
    std::uint32_t at = 0x01000000;           // each case has a place of its own
    const auto next = [&at] { return at += 0x01000000; };

    CHECK("first block", take(1, at, 0x10000) == none);
    if (!on) {
        for (const unsigned type : {1u, 2u, 5u, 5u, 6u}) CHECK("switch off", take(type, at, 0x10000) == none);
        turn("1");                           // too late: the first call has read it
        CHECK("switch read once", take(1, at, 0x10000) == none);
        std::puts("graphics memory: passed");
        return 0;
    }
    CHECK("same place", take(1, at, 0x10000) == Blocks{{kVideo + at, 0x10000}});
    turn("0");
    CHECK("switch read once", take(1, at, 0x10000) == Blocks{{kVideo + at, 0x10000}});
    CHECK("larger block", take(1, at - 0x1000, 0x12000) == Blocks{{kVideo + at, 0x10000}});

    // A target can lie across the new block, so the report is always the whole old block.
    next();
    CHECK("first block", take(1, at, 0x10000) == none);
    CHECK("old block begins earlier", take(1, at + 0x8000, 0x10000) == Blocks{{kVideo + at, 0x10000}});
    next();
    CHECK("first block", take(1, at, 0x10000) == none);
    CHECK("new block inside an old one", take(1, at + 0x4000, 0x1000) == Blocks{{kVideo + at, 0x10000}});
    // Neighbours live on. The game aligns its blocks to 128 bytes, so two of them can share a page.
    next();
    CHECK("first block", take(1, at, 0x10080) == none);
    CHECK("blocks that touch", take(1, at + 0x10080, 0x1000) == none && take(1, at - 0x1000, 0x1000) == none);
    // A block dies once: the third one meets the second one only, also where the first one was.
    next();
    CHECK("first block", take(1, at, 0x3000) == none);
    CHECK("reported once", take(1, at + 0x1000, 0x1000) == Blocks{{kVideo + at, 0x3000}});
    CHECK("reported once", take(1, at + 0x1000, 0x1000) == Blocks{{kVideo + at + 0x1000, 0x1000}});
    CHECK("reported once", take(1, at, 0x3000) == Blocks{{kVideo + at + 0x1000, 0x1000}});
    // The new block begins inside the first old one and ends inside the third.
    next();
    CHECK("first block", take(1, at + 0x5000, 0x3000) == none && take(1, at, 0x1000) == none);
    CHECK("first block", take(1, at + 0x2000, 0x1080) == none);
    CHECK("three old blocks", take(1, at + 0x800, 0x5000) ==
          Blocks{{kVideo + at, 0x1000}, {kVideo + at + 0x2000, 0x1080}, {kVideo + at + 0x5000, 0x3000}});
    CHECK("three old blocks", take(1, at, 0x8000) == Blocks{{kVideo + at + 0x800, 0x5000}});

    // The same offset is another place in the other memory. Linear and tiled blocks share one memory.
    next();
    CHECK("first block", take(1, at, 0x1000) == none);
    CHECK("video and main memory", take(5, at, 0x2000) == none);
    CHECK("types 1 and 2", take(2, at, 0x3000) == Blocks{{kVideo + at, 0x1000}});
    CHECK("types 1 and 2", take(1, at, 0x4000) == Blocks{{kVideo + at, 0x3000}});
    CHECK("types 5 and 6", take(6, at, 0x5000) == Blocks{{kMain + at, 0x2000}});
    CHECK("types 5 and 6", take(5, at, 0x6000) == Blocks{{kMain + at, 0x5000}});
    // The depth cull area, the block for unused tiles and the compression tags: no report, no entry, and the blocks at
    // the same offset live on.
    for (const unsigned type : {3u, 4u, 7u}) {
        next();
        CHECK("types 3, 4 and 7", take(type, at, 0x1000) == none && take(type, at, 0x1000) == none);
        CHECK("types 3, 4 and 7", take(1, at, 0x1000) == none && take(5, at, 0x1000) == none);
        CHECK("types 3, 4 and 7", take(type, at, 0x1000) == none);
        CHECK("types 3, 4 and 7", take(1, at, 0x1000) == Blocks{{kVideo + at, 0x1000}});
        CHECK("types 3, 4 and 7", take(5, at, 0x1000) == Blocks{{kMain + at, 0x1000}});
    }
    // No region came back. The words at address 0 look like one that meets a live block.
    next();
    put32(0, 1u << 29 | at);
    put32(4, 0x1000);
    CHECK("first block", take(1, at, 0x1000) == none);
    CHECK("nothing is free", take(1, at, 0x1000, 0) == none);
    CHECK("nothing is free", take(1, at, 0x1000) == Blocks{{kVideo + at, 0x1000}});
    next();
    CHECK("first block", take(1, at, 0x2000) == none);
    CHECK("size 0", take(1, at + 0x1000, 0) == none);
    CHECK("size 0", take(1, at, 0x2000) == Blocks{{kVideo + at, 0x2000}});
    CHECK("offset without an address", take(5, kUnmapped, 0x1000) == none && take(5, kUnmapped, 0x1000) == none);

    // The last page that an offset of 29 bits reaches, and a block that holds the last byte of all addresses.
    at = 0x1FFFF000;
    CHECK("first block", take(5, at, 0x1000) == none && take(1, at + 0x800, 0x100) == none);
    CHECK("last page of the offsets", take(5, at, 0x1000) == Blocks{{kMain + at, 0x1000}});
    CHECK("last byte of the addresses", take(1, at, 0x20001000) == Blocks{{kVideo + at + 0x800, 0x100}});
    CHECK("last byte of the addresses", take(1, at + 0x800, 0x100) == Blocks{{kVideo + at, 0x20001000}});

    two_threads(kAllocator, 0x10000000, patience(2));
    two_threads(kReport, 0x11000000, patience(3));
    std::puts("graphics memory: passed");
    return 0;
}
