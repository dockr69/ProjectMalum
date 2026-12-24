#pragma once
/* The MT7925 as the board has it: the loader's hand-over, the proof that BAR0 may be read, the DMA memory, the
 * firmware and bus mastering. Every access to a block that could be off is logged first. Used by the probe
 * (q8b_wifi_probe.cpp) and the driver (q8b_wifi.cpp), never both at once. */
#include "mt7925_mcu.hpp"

namespace malum::q8b_wifi_hw {

void step(const char *what) noexcept;                      /* "next: ...", and time for the line to get out */
bool stage(const char *what, mt7925::Err e) noexcept;      /* logs the outcome, true on kOk */

/* The hand-over, the path to the card and BAR0; false (with a line why) leaves the card untouched. */
bool open_card(mt7925::Io &io) noexcept;
/* The ownership state, logged; false if it cannot be read. */
bool state_readable(const mt7925::Io &io) noexcept;

bool pool_ready(mt7925::Pool &pool) noexcept;
bool work_ready(mt7925::Dev &dev) noexcept; /* the buffers, on the heap */
struct Firmware {
    const uint8_t *patch, *ram;
    size_t patch_size, ram_size;
};
bool firmware(Firmware &fw) noexcept;

void master_on() noexcept;
/* Stops WFDMA, takes bus mastering back and restores the root port. */
void master_off(const mt7925::Io &io) noexcept;

void dump(const mt7925::Dev &dev) noexcept; /* the engine and the rings, after a stage that did not work */

} // namespace malum::q8b_wifi_hw
