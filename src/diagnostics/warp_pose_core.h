#pragma once
#include <atomic>
#include <cstddef>
#include <cstdint>
namespace motorstorm::warp {
// Integer/bit fields only; guest floating-point values are never evaluated.
struct Record {
    std::uint64_t begin_tick=0,end_tick=0,sequence=0,span=0,guest_thread=0,guest_lr=0;
    std::uint32_t object=0,related=0,kind=0,phase=0;
    std::uint64_t argument_bits=0,guest_flip=0;
    std::uint32_t flags=0,host_thread=0,matrix_ea=0,node=0;
    std::uint32_t words[16]{};
};
static_assert(sizeof(Record)==160);
// One capture per process. No storage reclamation while guest threads exist.
class Buffer {
    std::atomic<std::uint64_t> gate_{1},next_{0},dropped_{0};
    Record* rows_=nullptr;
    std::size_t capacity_=0;
public:
    void prepare(Record* rows,std::size_t capacity) noexcept {
        rows_=rows;capacity_=capacity;
    }
    void open() noexcept { gate_.store(0,std::memory_order_release); }
    bool active() const noexcept { return !(gate_.load(std::memory_order_acquire)&1); }
    void close() noexcept { gate_.fetch_or(1,std::memory_order_acq_rel); }
    bool quiescent() const noexcept { return gate_.load(std::memory_order_acquire)==1; }
    bool append(Record row) noexcept {
        auto n=gate_.load(std::memory_order_acquire);
        do {
            if(n&1) return false;
        } while(!gate_.compare_exchange_weak(n,n+2,std::memory_order_acquire));
        const auto slot=next_.fetch_add(1,std::memory_order_relaxed);
        bool retained=slot<capacity_;
        if(retained) { row.sequence=slot;rows_[slot]=row; }
        else { dropped_.fetch_add(1,std::memory_order_relaxed);close(); }
        gate_.fetch_sub(2,std::memory_order_release);
        return retained;
    }
    std::uint64_t reserved() const noexcept { return next_.load(std::memory_order_acquire); }
    std::uint64_t size() const noexcept { const auto n=reserved();return n<capacity_?n:capacity_; }
    std::uint64_t dropped() const noexcept { return dropped_.load(std::memory_order_acquire); }
};
}
