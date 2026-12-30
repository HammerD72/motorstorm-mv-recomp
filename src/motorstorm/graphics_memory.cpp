// Graphics memory that gets a new owner: AllocateRegion 0xC909E8 (Ice::Render).
//
// The renderer keeps the picture of each render target on the GPU and writes it to guest memory when a CPU access needs
// it. The console has it there at once. So a target of the last track could still have a picture to write when the next
// track had its data in that memory: only scalar stores and file reads let an old picture land first. Vector stores (the
// copy of FwMemcpy), SPU transfers and the painter of the deformation map tell nobody. Also, the pages of old targets kept
// their marks, and each access of them took a slow way for the rest of the session.
//
// Every texture, vertex buffer and render target of the game comes from this one allocator. A block that meets an older
// one proves that the older one was freed. The hook then tells the renderer which old block is gone (vm_memory_given), and
// waits: when the game gets the new block, nothing of the old owner can write there any more.
//
// MS_MEMORY_GIVEN=0 turns it off. Guest addresses are those of the debug ELF.
#include "ppu_recomp.h"
#include "ps3emu/guest_read_sync.h"

#include <cstdint>
#include <cstdlib>
#include <iterator>
#include <map>
#include <mutex>

void game_original_allocate_region(ppu_context*);
extern "C" std::uint32_t cellGcmResolveLocated(int local, std::uint32_t offset);

namespace {
// The first free and the first used region, the size, the type and the alignment go in; the region comes back in r3, or 0.
// Region: +0 the type in the upper three bits and the RSX offset, +4 the size.
constexpr std::uint32_t kOffset = 0x1FFFFFFFu;
// Types: 1 and 2 are video memory (linear, tiled), 5 and 6 main memory. 3 is the depth cull area and 7 the compression
// tags: no memory of the CPU. 4 is one block of 64 KiB for unused tiles, taken at the start and never given back.
bool memory(unsigned type) { return type == 1 || type == 2 || type == 5 || type == 6; }

bool enabled() {
    static const bool value = [] {
        const char* const text = std::getenv("MS_MEMORY_GIVEN");
        return !(text && text[0] == '0' && !text[1]);
    }();
    return value;
}
}  // namespace

void motorstorm_allocate_region(ppu_context* context) {
    // The game has no lock here, and its movie thread allocates beside the main thread. The lock is held during the wait
    // too: a second thread can get another part of the same old block.
    static std::mutex mutex;
    const std::lock_guard<std::mutex> lock(mutex);
    const unsigned type = static_cast<std::uint32_t>(context->gpr[6]) >> 29;   // the call does not keep r6
    game_original_allocate_region(context);
    const std::uint32_t region = static_cast<std::uint32_t>(context->gpr[3]);
    if (!enabled() || !region || !memory(type)) return;
    const std::uint32_t size = vm_read32(region + 4);
    const std::uint32_t begin = cellGcmResolveLocated(type < 4, vm_read32(region) & kOffset);
    if (!size || begin == 0xFFFFFFFFu) return;

    static std::map<std::uint64_t, std::uint64_t> blocks;     // first byte: the byte behind
    const std::uint64_t end = std::uint64_t(begin) + size;
    auto old = blocks.lower_bound(begin);
    if (old != blocks.begin() && std::prev(old)->second > begin) --old;
    while (old != blocks.end() && old->first < end) {
        const std::uint64_t first = old->first, behind = old->second;
        old = blocks.erase(old);
        vm_memory_given(static_cast<std::uint32_t>(first), static_cast<std::uint32_t>(behind - first));   // all of it: a target can lie across the new block
    }
    blocks[begin] = end;
}
