#ifndef MOTORSTORM_VISIBILITY_OCCLUDERS_H
#define MOTORSTORM_VISIBILITY_OCCLUDERS_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* One input DMA of the stage: copies `size` bytes of main memory to the local store and returns zero
 * when it cannot. */
typedef int (*MotorstormOccluderRead)(uint32_t local_address, uint32_t address, uint32_t size, void* owner);

/* The occluder stage of a visibility job, 0x4C80 of SPU image 210 (debug US). `ls` is the local store of
 * 256 KiB and `arena` the address of the allocator that the job hands over. Call it in the float mode of
 * an SPU (spu_sf_simd_enter).
 *
 * Nonzero: the local store holds what the original leaves there, except its own dead stack frame.
 * Zero: the original has to run from its start. The state of the stage is then as it was. The input
 * buffers and the plane table can hold other bytes, but the original writes them again. */
int motorstorm_visibility_occluder_stage(uint8_t* ls, unsigned arena, MotorstormOccluderRead read, void* owner);

#ifdef __cplusplus
}
#endif

#endif
