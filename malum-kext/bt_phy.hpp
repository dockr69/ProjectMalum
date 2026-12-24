/* Asks for the 2M PHY on a new LE connection.
 *
 * bluetoothd sets 2M as the default (LE Set Default PHY) and leaves the change itself to the controller. On the Q8B it
 * read the remote features of a mouse that has 2M and then sent nothing more: the MT7925 does not start the change by
 * itself, so no PHY Update Complete came. LE Set PHY from here makes the controller report one, changed or not.
 *
 * A controller takes one command at a time, so this one waits for the host's and the host's wait for this one. */
#pragma once
#include "bt_link.hpp"

namespace malum::bt {

class PhyStarter {
  public:
    static constexpr uint32_t kCommand = 10u; /* bytes of LE Set PHY */
    static constexpr uint32_t kDone = 8u;     /* bytes of LE PHY Update Complete */

    /* A command from the host; false: not now. */
    bool host_command(uint16_t opcode) noexcept {
        if (own_) return false;
        if (opcode != kCompletedPackets) host_ = opcode;
        return true;
    }
    void host_not_sent() noexcept { host_ = 0u; }

    /* An event from the controller. False: it answers the command from here and is not for the host. 'fake' is set
     * when that command was refused: the host then gets done[] instead, or it would wait for ever. */
    bool event(const uint8_t *e, size_t len, uint8_t done[kDone], bool &fake) noexcept {
        fake = false;
        if (len >= 6u && e[0] == 0x0eu) answered(word(e + 3));
        if (len >= 6u && e[0] == 0x0fu) {
            const uint16_t opcode = word(e + 4);
            if (own_ && opcode == kSetPhy) {
                own_ = false;
                if (e[2] && !gone_) {
                    const uint8_t d[kDone] = {0x3eu, 6u, 0x0cu, 0u, uint8_t(handle_), uint8_t(handle_ >> 8), 1u, 1u};
                    for (uint32_t i = 0u; i < kDone; ++i)
                        done[i] = d[i];
                    fake = true;
                }
                return false;
            }
            answered(opcode);
        }
        if (len >= 6u && e[0] == 0x05u && !e[2]) forget(word(e + 3)); /* disconnected */
        /* LE Read Remote Features Complete, bit 8: LE 2M PHY */
        if (len >= 14u && e[0] == 0x3eu && e[2] == 0x04u && !e[3] && (e[7] & 1u) && count_ < kMax)
            wanted_[count_++] = word(e + 4);
        return true;
    }

    /* The command to send now, if there is one. */
    bool next(uint8_t c[kCommand]) noexcept {
        if (!count_ || own_ || host_) return false;
        handle_ = wanted_[0];
        gone_ = false;
        own_ = true;
        remove(0u);
        const uint8_t d[kCommand] = {uint8_t(kSetPhy), kSetPhy >> 8, 7u, uint8_t(handle_), uint8_t(handle_ >> 8),
                                     0u,               2u,           2u, 0u,               0u};
        for (uint32_t i = 0u; i < kCommand; ++i)
            c[i] = d[i];
        return true;
    }
    /* The command from next() could not be sent: it is tried again. */
    void not_sent() noexcept {
        own_ = false;
        if (!gone_ && count_ < kMax) wanted_[count_++] = handle_;
    }

    void reset() noexcept { *this = PhyStarter{}; }

  private:
    static constexpr uint16_t kSetPhy = 0x2032u, kCompletedPackets = 0x0c35u; /* the latter has no answer */
    static constexpr uint32_t kMax = 8u;

    uint16_t wanted_[kMax]{}, handle_ = 0u, host_ = 0u;
    uint32_t count_ = 0u;
    bool own_ = false, gone_ = false;

    static uint16_t word(const uint8_t *p) noexcept { return uint16_t(p[0] | (p[1] << 8)); }
    void answered(uint16_t opcode) noexcept {
        if (opcode == host_) host_ = 0u;
    }
    void remove(uint32_t at) noexcept {
        for (--count_; at < count_; ++at)
            wanted_[at] = wanted_[at + 1u];
    }
    void forget(uint16_t handle) noexcept {
        if (own_ && handle == handle_) gone_ = true;
        for (uint32_t i = count_; i--;)
            if (wanted_[i] == handle) remove(i);
    }
};

} // namespace malum::bt
