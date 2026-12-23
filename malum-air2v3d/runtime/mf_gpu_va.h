/* mf_gpu_va.h - a GPU address, as wide as the GPU's: 32 bits on the V3D, 64 with MF_GPU_VA64 (Adreno, whose
 * addresses begin at 4 GB). Everything linked together needs the same setting. */
#pragma once
#include <stdint.h>

#ifdef MF_GPU_VA64
typedef uint64_t mf_gpu_va;
#define MF_VA_X "llx" /* to print one in hexadecimal */
/* whether "size" bytes from "va" on leave the address space */
#define MF_VA_PAST_END(va, size) ((size) > UINT64_MAX - (va))
#else
typedef uint32_t mf_gpu_va;
#define MF_VA_X "x"
#define MF_VA_PAST_END(va, size) ((size) > (size_t)UINT32_MAX + 1 - (va))
#endif
/* For the V3D's own renderer (renderer/, the TFU), which another GPU never enters: the one place where an address
 * may be cut to 32 bits. */
#define V3D_VA(va) ((uint32_t)(va))
