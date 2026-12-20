#pragma once
/* A690 GMU firmware image layout and the HFI queues, KPI-free (host tests: tests/test_q8b_gpu.py).
 *
 * Ported from PureDarwin PDDRMmsm pd_msm_a6xx_gmu.c (sGmuRanges, a6xx_gmu_load, hfi_table_init, hfi_send),
 * commit 6c726b7b339d3bf6b71544f23198d8774e521647, src/Kernel/Extensions/PDDRMmsm/.
 * Copyright (c) 2026 The PureDarwin Project, SPDX-License-Identifier: MPL-2.0 OR BSD-2-Clause OR MIT (used under MIT).
 * Deliberate differences: the whole image is validated before anything is placed; a send checks the queue's
 * free space; an acknowledgement's read index and size are checked before use; the acknowledgement wait is
 * upstream's 1 s, not the source's 10 ms. Not board-verified. */

#include <stddef.h>
#include <stdint.h>

namespace ravyn::gmu {

enum : int { kOk = 0, kIo = -5, kNoSpace = -28, kInval = -22, kTimeout = -60 };

/* ---- firmware image (a660_gmu.bin): 16-byte block headers {va, size, -, -}, payload padded to 4 bytes ---- */

inline constexpr uint32_t kItcmEnd = 0x4000, kDtcmBase = 0x10004000, kDtcmEnd = 0x10008000;
/* Where the TCMs appear in GPU register words (GMU window): ITCM shows GMU address 0, DTCM kDtcmBase. */
inline constexpr uint32_t kItcmWindowWord = 0x1b400, kDtcmWindowWord = 0x1c400;

struct Range {
    uint32_t va, size;
};
/* The GMU address ranges the driver backs with memory (PDDRMmsm sGmuRanges, X13s layout). */
inline constexpr Range kRanges[] = {{0x00004000, 0x441000}, {0x00445000, 0x1000},  {0x00446000, 0x8000},
                                    {0x0044e000, 0xbb2000}, {0x60000000, 0x4000},  {0x60004000, 0x8000},
                                    {0x60400000, 0x7000}};

enum class Dest : uint8_t { Descriptor, Itcm, Dtcm, Memory };
struct Block {
    uint32_t va, size;
    uint32_t payload; /* byte offset of the payload in the image */
    Dest dest;
};

/* Parses and checks every block: in the image, and wholly in the ITCM, the DTCM or one of kRanges (a size-0
 * block is a descriptor). kInval for a bad image, kNoSpace when more than `cap` blocks. Trailing bytes shorter
 * than a header are ignored, as the source does. */
int parse_image(const uint8_t *img, size_t len, Block *out, size_t cap, size_t *count) noexcept;

/* ---- HFI: a table and two queues of 1024 words in GMU memory ---- */

inline constexpr uint32_t kHfiTable = 0x60008000, kHfiQ0 = 0x60009000, kHfiQ1 = 0x6000a000, kQWords = 1024;
/* The region the CPU needs, from kHfiTable to the end of queue 1, in words. */
inline constexpr uint32_t kHfiWords = (kHfiQ1 + kQWords * 4 - kHfiTable) / 4;
inline constexpr uint32_t kQhRead = 10, kQhWrite = 11;

/* Fresh table, both queues empty (before every GMU boot). */
void hfi_table_init(uint32_t *region) noexcept;
uint32_t *hfi_qhdr(uint32_t *region, int q) noexcept;

inline constexpr uint32_t hfi_header(uint32_t id, uint32_t size, uint32_t type, uint32_t seq) noexcept {
    return id | size << 8 | type << 16 | (seq & 0xfffu) << 20;
}

struct HfiEnv {
    void *ctx;
    void (*barrier)(void *ctx);
    void (*doorbell)(void *ctx);   /* GMU_HOST2GMU_INTR_SET = 1 */
    bool (*ack_pending)(void *ctx); /* GMU_GMU2HOST_INTR_INFO bit 0 */
    void (*ack_clear)(void *ctx);  /* GMU_GMU2HOST_INTR_CLR = 1 */
    void (*delay_us)(void *ctx, uint32_t us);
};

/* Acknowledgement budget: upstream a6xx_hfi.c polls GMU2HOST_INTR_INFO every 100 us for up to 1 s (PDDRMmsm: 10 ms). */
inline constexpr uint32_t kHfiAckPollUs = 100, kHfiAckPolls = 10000;

/* Queues message `id` with `n` payload words on queue 0, rings the doorbell, waits up to 1 s for the GMU and
 * reads its acknowledgement from queue 1. kNoSpace when queue 0 lacks room (nothing written), kTimeout without an
 * acknowledgement, kIo for an empty, malformed or mismatched one or a non-zero error. */
int hfi_send(const HfiEnv &e, uint32_t *region, uint32_t &seq, uint32_t id, const uint32_t *payload,
             uint32_t n) noexcept;

} // namespace ravyn::gmu
