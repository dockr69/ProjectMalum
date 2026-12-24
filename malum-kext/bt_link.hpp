#pragma once
/* The seam between a Bluetooth controller (USB, UART) and the serial port /dev/cu.BLTH that bluetoothd opens.
 * Whole HCI packets cross it, without the H4 type byte in the data. Free of kernel calls. */
#include <stddef.h>
#include <stdint.h>

namespace malum::bt {

enum class Packet : uint8_t { kCommand = 1, kAcl = 2, kSco = 3, kEvent = 4, kIso = 5 }; /* the H4 type bytes */

/* Controller side. send() copies the packet; false: not ready or full, try again later. Any thread that may block. */
struct Controller {
    void *ctx;
    bool (*send)(void *ctx, Packet type, const uint8_t *data, size_t len);
};

/* Port side, called by the controller. received() copies the packet and may run on the USB event thread: no waiting. */
struct Host {
    void *ctx;
    void (*received)(void *ctx, Packet type, const uint8_t *data, size_t len);
    void (*ready)(void *ctx, bool up); /* firmware runs and HCI reset was answered; false: unplugged or dead */
};

} // namespace malum::bt
