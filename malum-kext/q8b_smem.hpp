#pragma once
/* Read-only view of Qualcomm shared memory (SMEM) for the Q8B ADSP probe, free of kernel calls (host-tested in
 * tests/q8b_smem.cpp). Layout as Linux reads it (drivers/soc/qcom/smem.c; written fresh from that description):
 *
 *   partition table  last 4 KiB of the region: "$TOC", version, entry count, then 48-byte entries
 *                    (offset, size, flags, host0, host1 LE16, cacheline)
 *   partition        "$PRT", host0, host1, size, offset_free_uncached, offset_free_cached (32-byte header);
 *                    "uncached" items grow up from the header, "cached" items grow down from the end; each has a
 *                    16-byte header (canary 0xa5a5, item, size, padding_data, padding_hdr)
 *   lookup           the APPS partition shared with the remote host, else the global partition (both hosts 0xfffe)
 *
 * A DSP that has booted writes its outbound SMP2P item (drivers/soc/qcom/smp2p.c: "$SMP", pids, entry count, then
 * 16 entries of name[16] + value). Linux takes bit 1 of the entry "slave-kernel" as the remoteproc's "ready"
 * interrupt and bit 0 as "fatal" (sc8280xp.dtsi remoteproc_adsp interrupts-extended, smp2p-adsp). Only aligned
 * 32-bit reads are made, so the region can be mapped as device memory. */
#include <stdint.h>

namespace malum::q8b_smem {

/* SMEM on the SC8280XP: sc8280xp.dtsi smem-region@80900000, reg <0 0x80900000 0 0x200000> */
inline constexpr uint64_t kPhys = 0x80900000;
inline constexpr uint32_t kSize = 0x200000;

struct Mem {
    void *ctx;
    uint32_t size;                               // bytes of the region the reader may touch
    uint32_t (*rd32)(void *ctx, uint32_t off);   // off is 4-byte aligned and below size
};

struct Part {
    uint32_t base, size, cacheline;
    bool global;
};

/* The partition item lookups for remote_host go to; false if the table or the partition is missing or invalid. */
bool find_partition(const Mem &m, uint16_t remote_host, Part &out) noexcept;
/* Offset (in the region) and length of item in the partition; false if absent or a header is invalid. `absent` is set
 * only when the whole partition was walked without finding a fault or the item. */
bool find_item(const Mem &m, const Part &p, uint16_t item, uint32_t &off, uint32_t &len,
               bool *absent = nullptr) noexcept;

struct DspSpec {
    const char *name;   // for the log
    uint16_t host;      // SMEM host / remote-pid
    uint16_t item;      // the DSP's outbound SMP2P item (qcom,smem index 0, SMP2P_INBOUND for Linux)
    uint16_t crash_item;  // its crash reason, in the global partition (qcom_q6v5_pas.c crash_reason_smem)
};
/* sc8280xp.dtsi: smp2p-adsp qcom,smem = <443>, <429>, remote-pid 2; smp2p-nsp0 <94>, <432>, remote-pid 5 */
inline constexpr DspSpec kAdsp{"adsp", 2, 443, 423};
inline constexpr DspSpec kCdsp{"cdsp", 5, 94, 601};

enum class State : uint8_t { kNoTable, kNoPartition, kCorrupt, kNoItem, kBadItem, kNoEntry, kNotReady, kReady, kFatal };

struct Dsp {
    State state;
    uint32_t value;  // the "slave-kernel" bits when found
    bool own_partition;  // looked up in the DSP's own partition, not in the global one
};

inline constexpr uint32_t kBitFatal = 1u << 0, kBitReady = 1u << 1, kBitHandover = 1u << 2;

Dsp probe(const Mem &m, const DspSpec &dsp) noexcept;
/* Proof that the DSP has not booted: its own partition is there, sound to the end, and without its SMP2P item. */
constexpr bool not_booted(const Dsp &d) noexcept { return d.state == State::kNoItem && d.own_partition; }
const char *state_name(State s) noexcept;

/* The DSP's SMP2P item as it stands, for the log. */
inline constexpr uint32_t kSmp2pEntries = 16, kSmp2pName = 16;
struct Smp2pView {
    uint32_t version, features, local_pid, remote_pid, total, valid, flags;  // valid: at most kSmp2pEntries
    struct {
        char name[kSmp2pName + 1];
        uint32_t value;
    } entry[kSmp2pEntries];
};
/* False without an item carrying "$SMP". */
bool read_smp2p(const Mem &m, const DspSpec &dsp, Smp2pView &out) noexcept;
/* The DSP's crash reason, made printable and cut to len - 1; false (and empty) when there is none. */
bool read_crash_reason(const Mem &m, const DspSpec &dsp, char *out, uint32_t len) noexcept;

}  // namespace malum::q8b_smem
