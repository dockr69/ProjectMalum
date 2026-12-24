#pragma once
/* MT7925 USB Bluetooth: bring-up and HCI data path over an abstract USB device, free of kernel calls
 * (host-tested in tests/mt7925_bt.cpp). The xHCI glue is mt7925_bt_usb.cpp. Protocol facts as Linux btmtk.c /
 * btusb use them; none of it has been run on the hardware yet.
 *
 *   registers  vendor IN 0x63; UHW write vendor OUT 0x02 (bmRequestType 0x5e)
 *   commands   class OUT on endpoint 0; WMT is HCI vendor command 0xfc6f
 *   WMT acks   polled from endpoint 0 (vendor IN, request 1, wValue 0x30), not from the interrupt endpoint
 *   events     interrupt IN; ACL over the bulk pair */
#include "bt_link.hpp"
#include "mt7925_bt_fw.hpp"

namespace malum::mt7925bt {

/* kNone: nothing to read yet, or no free transmit buffer. kGone: unplugged. */
enum class Io : uint8_t { kOk, kNone, kError, kGone };

struct Usb {
    void *ctx;
    Io (*control_in)(void *ctx, uint8_t type, uint8_t req, uint16_t value, uint16_t index, uint8_t *data,
                     uint16_t len, uint32_t *got);
    Io (*control_out)(void *ctx, uint8_t type, uint8_t req, uint16_t value, uint16_t index,
                      const uint8_t *data, uint16_t len);
    /* One completed transfer each, never waiting. */
    Io (*interrupt_in)(void *ctx, uint8_t *data, uint32_t cap, uint32_t *got);
    Io (*bulk_in)(void *ctx, uint8_t *data, uint32_t cap, uint32_t *got);
    Io (*bulk_out)(void *ctx, const uint8_t *data, uint32_t len);
    void (*sleep_us)(void *ctx, uint32_t us);
    uint64_t (*now_us)(void *ctx);
    /* fmt is a printf format with at most two %x-style arguments, a and b. */
    void (*log)(void *ctx, const char *fmt, uint32_t a, uint32_t b);
};

struct Firmware {
    const uint8_t *data; /* nullptr: there is none */
    size_t size;
};
using FirmwareFn = Firmware (*)(const char *name) noexcept;

enum class Fault : uint8_t {
    kOk,
    kGone,
    kRegisterRead,
    kWrongChip,
    kNoFirmware,
    kBadFirmware,
    kWmtSend,
    kWmtPoll,
    kWmtTimeout,
    kWmtShort,
    kWmtOversized,
    kWmtBadEvent,
    kWmtWrongOp,
    kSectionBusy,
    kBlockRefused,
    kEndpointReset,
    kHciSend,
    kHciTimeout,
    kHciMalformed,
    kHciStatus,
    kInterruptIn,
    kBulkIn,
};
const char *fault_name(Fault f) noexcept;

inline constexpr uint32_t kMaxCommand = 3u + 255u;
inline constexpr uint32_t kMaxEvent = 2u + 255u;
inline constexpr uint32_t kMaxAcl = 2048u;        /* header included */
inline constexpr uint32_t kEventTransfer = 1024u; /* largest interrupt IN transfer */
inline constexpr uint32_t kAclTransfer = 2048u;   /* largest bulk IN transfer */
inline constexpr uint32_t kWmtTimeoutUs = 5000000u;
inline constexpr uint32_t kHciTimeoutUs = 2000000u;

/* Joins HCI packets split over transfers, and splits transfers that hold several. */
struct Assembler {
    uint8_t *buf;
    uint32_t cap;
    uint32_t hdr; /* header bytes */
    bool wide;    /* length field: LE16 at 2 (ACL) instead of a byte at 1 (events) */
    uint32_t have = 0u;

    /* Takes bytes from p; true: buf holds one packet of `have` bytes (reset() before the next). bad: the packet
     * cannot fit; it and the rest of the transfer are dropped. */
    bool feed(const uint8_t *&p, uint32_t &n, bool &bad) noexcept;
    void reset() noexcept { have = 0u; }
};

class Driver {
  public:
    void init(const Usb &usb, const bt::Host &host) noexcept;
    /* Chip id, firmware download, function enable, HCI reset, read local version; then host.ready(true). */
    Fault bring_up(FirmwareFn firmware) noexcept;
    /* Reads what has arrived and hands whole packets to the host. Any result but kOk is final. */
    Fault poll() noexcept;
    /* bt::Controller::send. A packet that can never be sent (SCO, ISO, wrong length) is logged, dropped and
     * reported as taken: false would have the caller try it for ever. */
    bool send(bt::Packet type, const uint8_t *data, size_t len) noexcept;
    bool up() const noexcept { return __atomic_load_n(&up_, __ATOMIC_ACQUIRE); }

  private:
    Usb usb_{};
    bt::Host host_{};
    bool up_ = false;
    /* The HCI command whose completion bring_up waits for. */
    uint16_t waiting_ = 0u;
    bool answered_ = false;
    uint8_t reply_[16]{}; /* its return parameters */
    uint32_t reply_len_ = 0u;
    Fault answer_fault_ = Fault::kOk;
    Fault dead_ = Fault::kOk; /* once set, poll() repeats it */

    Assembler event_{};
    Assembler acl_{};
    uint8_t event_buf_[kMaxEvent]{};
    uint8_t acl_buf_[kMaxAcl]{};
    uint8_t event_rx_[kEventTransfer]{};
    uint8_t acl_rx_[kAclTransfer]{};

    void note(const char *fmt, uint32_t a = 0u, uint32_t b = 0u) noexcept { usb_.log(usb_.ctx, fmt, a, b); }
    Fault read_register(uint32_t reg, uint32_t &value) noexcept;
    Fault wmt(uint8_t *cmd, size_t len, uint8_t &flag, uint16_t *status) noexcept;
    Fault download(const Firmware &fw) noexcept;
    Fault command(uint16_t opcode) noexcept;
    Fault steps(FirmwareFn firmware) noexcept;
    void on_event() noexcept;
    void on_acl() noexcept;
    void deliver(bt::Packet type, const uint8_t *data, uint32_t len) noexcept;
    void down() noexcept;
};

/* The Bluetooth interface in a configuration descriptor. */
struct Endpoint {
    uint8_t address; /* 0: none */
    uint8_t interval;
    uint16_t mps;
    uint8_t burst;
};
struct Layout {
    bool found; /* an interface e0/01/01 with interrupt IN, bulk IN and bulk OUT */
    uint8_t interface_number;
    Endpoint interrupt_in, bulk_in, bulk_out;
};
using LogFn = void (*)(void *ctx, const char *fmt, uint32_t a, uint32_t b);
/* log (may be null) gets every interface, altsetting and endpoint of the descriptor. */
Layout find_layout(const uint8_t *cfg, uint32_t len, LogFn log, void *ctx) noexcept;

/* /chosen/malum-bt-fw as malum-xlate/q8b/q8b_dt.py writes it: `reg` <physical address, size>, both LE64, and
 * `file`, the image's name in 64 zero-padded bytes. */
inline constexpr uint32_t kMaxFirmwareSize = 4u << 20;
inline constexpr uint32_t kFileNameSize = 64u;
/* False for an empty, unaligned or oversized range, or one that wraps. */
bool parse_fw_place(const uint8_t reg[16], uint64_t &pa, size_t &size) noexcept;
/* The file is the last component of the path the driver asks for. */
bool file_is(const char file[kFileNameSize], const char *path) noexcept;

/* MediaTek's own vendor id, or a third-party id that Linux lists for the MT7925. */
bool known_device(uint16_t vid, uint16_t pid) noexcept;

} // namespace malum::mt7925bt
