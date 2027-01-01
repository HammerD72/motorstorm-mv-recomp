#ifndef MOTORSTORM_VISIBILITY_OCCLUDERS_H
#define MOTORSTORM_VISIBILITY_OCCLUDERS_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* One input DMA of the stage: copies `size` bytes of main memory to the local store and returns zero
 * when it cannot. */
typedef int (*MotorstormOccluderRead)(uint32_t local_address, uint32_t address, uint32_t size, void* owner);

/* Why the stage did not run. `refusal` gets the cause when the stage returns zero. */
typedef enum {
    OCCLUDER_NO_FLOAT_MODE,   /* the host has no fast float mode of the SPU here, or the build has none */
    OCCLUDER_NO_LIST,         /* no body, more bodies than the table holds, or another plane table */
    OCCLUDER_NO_BUFFERS,      /* the allocator gives no buffer inside the local store */
    OCCLUDER_NO_BODY,         /* a body without a face, an edge or a corner, or with more corners than the buffer holds */
    OCCLUDER_NO_INDEX,        /* a face names an edge, or an edge a corner, that is not there */
    OCCLUDER_NO_MEMORY        /* a read of main memory was refused */
} MotorstormOccluderRefusal;

/* The occluder stage of a visibility job, 0x4C80 of SPU image 210 (debug US). `ls` is the local store of
 * 256 KiB and `arena` the address of the allocator that the job hands over. Call it in the float mode of
 * an SPU (spu_sf_simd_enter).
 *
 * Nonzero: the local store holds what the original leaves there, except its own dead stack frame.
 * Zero: the original has to run from its start. The state of the stage is then as it was. The input
 * buffers and the plane table can hold other bytes, but the original writes them again. `*refusal` says why. */
int motorstorm_visibility_occluder_stage(uint8_t* ls, unsigned arena, MotorstormOccluderRead read, void* owner,
                                         MotorstormOccluderRefusal* refusal);

#ifdef __cplusplus
}
#endif

#endif
