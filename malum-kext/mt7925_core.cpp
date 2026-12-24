/* See mt7925_core.hpp. */
#include "mt7925_core.hpp"

namespace malum::mt7925 {

namespace {

constexpr uint32_t kDirectLimit = 0x200000u, kWindowBytes = 0x10000u;
constexpr uint32_t kAllOnes = 0xffffffffu;

/* Linux __mt7925_reg_addr, the MT7925's table: chip address, BAR offset, size. */
struct Map {
    uint32_t chip, bar, size;
};
constexpr Map kFixed[] = {
    {0x830c0000, 0x000000, 0x1000},  {0x54000000, 0x002000, 0x1000},  {0x55000000, 0x003000, 0x1000},
    {0x56000000, 0x004000, 0x1000},  {0x57000000, 0x005000, 0x1000},  {0x58000000, 0x006000, 0x1000},
    {0x59000000, 0x007000, 0x1000},  {0x820c0000, 0x008000, 0x4000},  {0x820c8000, 0x00c000, 0x2000},
    {0x820cc000, 0x00e000, 0x2000},  {0x74030000, 0x010000, 0x1000},  {0x820e0000, 0x020000, 0x400},
    {0x820e1000, 0x020400, 0x200},   {0x820e2000, 0x020800, 0x400},   {0x820e3000, 0x020c00, 0x400},
    {0x820e4000, 0x021000, 0x400},   {0x820e5000, 0x021400, 0x800},   {0x820ce000, 0x021c00, 0x200},
    {0x820e7000, 0x021e00, 0x200},   {0x820cf000, 0x022000, 0x1000},  {0x820e9000, 0x023400, 0x200},
    {0x820ea000, 0x024000, 0x200},   {0x820eb000, 0x024200, 0x400},   {0x820ec000, 0x024600, 0x200},
    {0x820ed000, 0x024800, 0x800},   {0x820ca000, 0x026000, 0x2000},  {0x820d0000, 0x030000, 0x10000},
    {0x40000000, 0x070000, 0x10000}, {0x00400000, 0x080000, 0x10000}, {0x00410000, 0x090000, 0x10000},
    {0x820f0000, 0x0a0000, 0x400},   {0x820f1000, 0x0a0600, 0x200},   {0x820f2000, 0x0a0800, 0x400},
    {0x820f3000, 0x0a0c00, 0x400},   {0x820f4000, 0x0a1000, 0x400},   {0x820f5000, 0x0a1400, 0x800},
    {0x820f7000, 0x0a1e00, 0x200},   {0x820f9000, 0x0a3400, 0x200},   {0x820fa000, 0x0a4000, 0x200},
    {0x820fb000, 0x0a4200, 0x400},   {0x820fc000, 0x0a4600, 0x200},   {0x820fd000, 0x0a4800, 0x800},
    {0x820c4000, 0x0a8000, 0x4000},  {0x820b0000, 0x0ae000, 0x1000},  {0x80020000, 0x0b0000, 0x10000},
    {0x81020000, 0x0c0000, 0x10000}, {0x7c020000, 0x0d0000, 0x10000}, {0x7c060000, 0x0e0000, 0x10000},
    {0x7c000000, 0x0f0000, 0x10000}, {0x70020000, 0x1f0000, 0x10000}, {0x7c500000, 0x060000, 0x200000},
};

void note(const Io &io, const char *what, uint32_t offset) noexcept {
    if (io.note) io.note(io.ctx, what, offset);
}

Err access(const Io &io, uint32_t addr, bool write, uint32_t &value) noexcept {
    const Target t = resolve(addr);
    const bool remap = t.window != Window::kBar;
    if (io.bar_size < 4 || t.offset > io.bar_size - 4 || (remap && io.bar_size < kMinBarSize)) return Err::kOutOfBar;
    uint32_t saved = 0;
    if (remap) {
        note(io, "read the L1 remap register", kRemapL1);
        saved = io.rd(io.ctx, kRemapL1);
        if (saved == kAllOnes) return Err::kNoDevice;
        const uint32_t base = t.window == Window::kL1 ? addr : kRemapL2Base;
        note(io, "write the L1 remap register", kRemapL1);
        io.wr(io.ctx, kRemapL1, (saved & 0xffffu) | (base & 0xffff0000u));
        if (t.window == Window::kL2) {
            note(io, "write the L2 remap register", kRemapL2);
            io.wr(io.ctx, kRemapL2, addr);
        }
        (void)io.rd(io.ctx, kRemapL1); /* the read pushes the posted writes */
    }
    note(io, write ? "write" : "read", t.offset);
    if (write)
        io.wr(io.ctx, t.offset, value);
    else
        value = io.rd(io.ctx, t.offset);
    if (remap) {
        note(io, "restore the L1 remap register", kRemapL1);
        io.wr(io.ctx, kRemapL1, saved);
    }
    return Err::kOk;
}

/* Writes `request` to LPCTL until the ownership bit reads `want`. */
Err own(const Io &io, uint32_t request, uint32_t want, uint32_t settle_us, Err timeout) noexcept {
    if (io.bar_size < kLpctlOffset + 4u) return Err::kOutOfBar;
    for (uint32_t i = 0; i < kOwnTries; ++i) {
        if (i == 0) note(io, request == kSetOwn ? "write SET_OWN and poll" : "write CLR_OWN and poll", kLpctlOffset);
        io.wr(io.ctx, kLpctlOffset, request);
        if (settle_us) io.sleep_us(io.ctx, settle_us);
        for (uint32_t p = 0; p < kOwnPolls; ++p) {
            const uint32_t v = io.rd(io.ctx, kLpctlOffset);
            if (v == kAllOnes) return Err::kNoDevice;
            if ((v & kOwnSync) == want) return Err::kOk;
            io.sleep_us(io.ctx, kOwnPollUs);
        }
    }
    return timeout;
}

uint32_t be32(const uint8_t *p) noexcept {
    return uint32_t(p[0]) << 24 | uint32_t(p[1]) << 16 | uint32_t(p[2]) << 8 | p[3];
}
uint32_t le32(const uint8_t *p) noexcept {
    return uint32_t(p[3]) << 24 | uint32_t(p[2]) << 16 | uint32_t(p[1]) << 8 | p[0];
}
void text(char *to, const uint8_t *from, uint32_t n) noexcept {
    uint32_t i = 0;
    for (; i < n && from[i] >= 0x20 && from[i] < 0x7f; ++i)
        to[i] = static_cast<char>(from[i]);
    to[i] = 0;
}

constexpr size_t kPatchHeader = 96, kPatchEntry = 64, kRamTrailer = 36, kRamEntry = 40;
constexpr uint32_t kPatchSectionInfo = 2; /* low half of a section's type */

} // namespace

const char *err_name(Err e) noexcept {
    switch (e) {
    case Err::kOk: return "ok";
    case Err::kOutOfBar: return "register outside the BAR";
    case Err::kNoDevice: return "device reads all ones";
    case Err::kFwOwnTimeout: return "firmware own timed out";
    case Err::kDrvOwnTimeout: return "driver own timed out";
    case Err::kWrongChip: return "not an MT7925";
    case Err::kPatchShort: return "patch file too short";
    case Err::kPatchSectionCount: return "patch section count";
    case Err::kPatchSectionType: return "patch section type";
    case Err::kPatchSectionRange: return "patch section outside the file";
    case Err::kRamShort: return "RAM code file too short";
    case Err::kRamRegionCount: return "RAM code region count";
    case Err::kRamRegionRange: return "RAM code region outside the file";
    case Err::kBadPool: return "unusable DMA memory";
    case Err::kResetTimeout: return "subsystem reset timed out";
    case Err::kDmaBusy: return "DMA engine stayed busy";
    case Err::kRingRefused: return "ring register did not take its value";
    case Err::kTxTimeout: return "card did not take the buffer";
    case Err::kEventTimeout: return "no answer from the MCU";
    case Err::kTooLong: return "message too long";
    case Err::kPatchSemaphore: return "patch semaphore not granted";
    case Err::kPatchRefused: return "patch refused";
    case Err::kNotReady: return "firmware not running";
    case Err::kNoCapability: return "no capability data";
    case Err::kMcuRefused: return "the MCU refused the command";
    case Err::kBadClc: return "bad CLC table";
    case Err::kNoBuffer: return "no free transmit buffer";
    }
    return "unknown";
}

Target resolve(uint32_t addr) noexcept {
    if (addr < kDirectLimit) return {Window::kBar, addr};
    for (const Map &m : kFixed)
        if (addr >= m.chip && addr - m.chip < m.size) return {Window::kBar, m.bar + (addr - m.chip)};
    const bool l1 = (addr >= 0x18000000u && addr < 0x18c00000u) || (addr >= 0x70000000u && addr < 0x78000000u) ||
                    (addr >= 0x7c000000u && addr < 0x7c400000u);
    if (l1) return {Window::kL1, kRemapWindow + (addr & (kWindowBytes - 1))};
    return {Window::kL2, kRemapWindow};
}

Err read32(const Io &io, uint32_t addr, uint32_t &value) noexcept {
    return access(io, addr, false, value);
}

Err write32(const Io &io, uint32_t addr, uint32_t value) noexcept {
    return access(io, addr, true, value);
}

Err firmware_own(const Io &io) noexcept {
    return own(io, kSetOwn, kOwnSync, 0, Err::kFwOwnTimeout);
}

Err driver_own(const Io &io) noexcept {
    /* the settle time Linux adds when ASPM is on; the board's firmware turns ASPM on */
    return own(io, kClrOwn, 0, kClrOwnSettleUs, Err::kDrvOwnTimeout);
}

Err read_chip(const Io &io, Chip &chip) noexcept {
    chip = {};
    if (const Err e = read32(io, kChipId, chip.id); e != Err::kOk) return e;
    if (chip.id == kAllOnes) return Err::kNoDevice;
    if (const Err e = read32(io, kHwRev, chip.rev); e != Err::kOk) return e;
    return (chip.id & 0xffffu) == 0x7925u ? Err::kOk : Err::kWrongChip;
}

Err parse_patch(const uint8_t *file, size_t size, Patch &patch) noexcept {
    patch = {};
    if (!file || size < kPatchHeader) return Err::kPatchShort;
    text(patch.build_date, file, 16);
    text(patch.platform, file + 16, 4);
    patch.hw_sw_ver = be32(file + 20);
    patch.patch_ver = be32(file + 24);
    const uint32_t n = be32(file + 44);
    if (n == 0 || n > kMaxPatchSections) return Err::kPatchSectionCount;
    const size_t table_end = kPatchHeader + n * kPatchEntry;
    if (size < table_end) return Err::kPatchShort;
    for (uint32_t i = 0; i < n; ++i) {
        const uint8_t *e = file + kPatchHeader + i * kPatchEntry;
        if ((be32(e) & 0xffffu) != kPatchSectionInfo) return Err::kPatchSectionType;
        PatchSection &s = patch.section[i];
        s.offset = be32(e + 4);
        s.addr = be32(e + 12);
        s.len = be32(e + 16);
        s.sec_info = be32(e + 20);
        if (s.len == 0 || s.offset < table_end || s.offset > size || s.len > size - s.offset)
            return Err::kPatchSectionRange;
    }
    patch.sections = n;
    return Err::kOk;
}

Err parse_ram(const uint8_t *file, size_t size, Ram &ram) noexcept {
    ram = {};
    if (!file || size < kRamTrailer) return Err::kRamShort;
    const uint8_t *t = file + size - kRamTrailer;
    ram.chip_id = t[0];
    ram.eco = t[1];
    const uint32_t n = t[2];
    text(ram.fw_version, t + 7, 10);
    text(ram.build_date, t + 17, 15);
    if (n == 0 || n > kMaxRamRegions) return Err::kRamRegionCount;
    if (size - kRamTrailer < n * kRamEntry) return Err::kRamShort;
    const size_t data = size - kRamTrailer - n * kRamEntry; /* the regions' bytes lie in front of the table */
    size_t at = 0;
    for (uint32_t i = 0; i < n; ++i) {
        const uint8_t *e = file + data + i * kRamEntry;
        RamRegion &r = ram.region[i];
        r.addr = le32(e + 16);
        r.len = le32(e + 20);
        r.feature_set = e[24];
        r.type = e[25];
        if (r.len > data - at) return Err::kRamRegionRange;
        r.offset = static_cast<uint32_t>(at);
        at += r.len;
    }
    ram.regions = static_cast<uint8_t>(n);
    return Err::kOk;
}

} // namespace malum::mt7925
