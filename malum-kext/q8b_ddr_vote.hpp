#pragma once
/* A DDR bandwidth vote of the application processor through RPMh, KPI-free (host test: tests/gpu_ddr_driver.cpp).
 * Off by default; boot argument malum_gpu_ddr: 1 reads the command database and the controller and logs, 2 also
 * votes. Every register and its address: docs/research/2026-12-24-q8b-ddr-vote.md. Register facts from Linux's
 * rpmh-rsc.c, cmd-db.c and sc8280xp descriptions; no code taken over. Not board-verified. */

#include <stdint.h>

namespace malum::q8b_ddr {

enum : int { kOk = 0, kOff = 1, kNoDb = -1, kNoBcm = -2, kBusy = -3, kTimeout = -4 };

inline constexpr uint64_t kDbPhys = 0x80860000; /* command database */
inline constexpr uint32_t kDbSize = 0x20000;
inline constexpr uint64_t kRscPhys = 0x18220000; /* apps_rsc, DRV 2: the one the OS owns */
inline constexpr uint32_t kRscSize = 0x10000;
inline constexpr uint32_t kTcsBase = 0xd00; /* from the DRV's base */
inline constexpr uint32_t kActiveTcs = 2;   /* TCS 0 and 1 take active-only requests */
inline constexpr uint32_t kAmcEnable = 1u << 16, kTrigger = 1u << 24;

/* offsets from a TCS's registers (kTcsBase + tcs * tcs_stride), a command's at + n * cmd_stride */
struct Layout {
    uint32_t tcs_stride, cmd_stride, control, status, cmd_enable, cmd_msgid, cmd_addr, cmd_data, cmd_status;
};
Layout layout(uint32_t major) noexcept;

struct Env {
    void *ctx;
    uint32_t (*db)(void *ctx, uint32_t off); /* 32-bit reads of the database */
    uint32_t (*rd)(void *ctx, uint32_t off); /* the controller's registers, from its base */
    void (*wr)(void *ctx, uint32_t off, uint32_t v);
    void (*delay)(void *ctx, uint32_t us);
    void (*log)(const char *fmt, uint32_t a, uint32_t b);
};

/* level 0: kOff without a single access */
int run(const Env &e, int level) noexcept;

} // namespace malum::q8b_ddr
