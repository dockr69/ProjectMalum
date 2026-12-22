#pragma once
/* IOUSBDeviceController contract on macOS 27 vma2, recovered from the kernelcache: IOUSBDeviceFamily's own code
 * and AppleVirtIOUSBDeviceController, the one in-kernel controller. Each value names its evidence (function and
 * instruction); tests/test_q8b_usb.py TestUsbDevAbi checks the words against the kernelcache. Spec:
 * docs/superpowers/specs/2026-12-18-q8b-usb-ncm-design.md, "Recovered contract". */

#include <stdint.h>

namespace malum::usbdev::abi {

/* _IOUSBDeviceIORequestTag, filled by IOUSBDeviceController::io() and handed to the ioGated hook. */
inline constexpr uint32_t kReqEndpoint = 0;   /* u32 endpoint address, bit 7 = IN; io: str w25, [x0] */
inline constexpr uint32_t kReqBuffer = 8;     /* IOMemoryDescriptor *; io: str x24, [x0, #8] */
inline constexpr uint32_t kReqStatus = 40;    /* IOReturn, 0 = done; completeEndpointIO: ldr w2, [x19, #40] */
inline constexpr uint32_t kReqTimeoutMs = 44; /* u32; io: str w22, [x21, #44] */
inline constexpr uint32_t kReqLength = 64;    /* u64 bytes requested; io: str x23, [x21, #64] */
inline constexpr uint32_t kReqActual = 72;    /* u64 bytes moved; VirtIO startNonIsocEndpoint: str x8 */
inline constexpr uint32_t kReqCompletion = 80; /* IOUSBDeviceCompletion {target, action, param}; io: str q0 */

/* IOUSBDeviceController keeps its IOUSBDeviceControlRequest here (VirtIO handleSetupRequest: ldr x0, [x19, #488]).
 * A setup packet goes in as inputSetupPacket(setup) then processSetupPacket(); OUT data of a control transfer as
 * inputDataPacket(buf, len); the host's zero-length OUT status after an IN data stage as inputDataPacket(0, 0). */
inline constexpr uint32_t kCtrlControlRequest = 488;
inline constexpr uint32_t kCrState = 12; /* u32 state; handleSetupRequest: ldr w8, [x0, #12] */
inline constexpr uint32_t kCrStateIdle =
    1; /* statusStageWriteCompletion: mov w8, #1; (state & ~8) == 1 idle */
inline constexpr uint32_t kCrStateOutData = 5; /* receiveControlOutData: mov w8, #5 (5 and 6 take OUT data) */
inline constexpr uint32_t kCrStateInData = 3;  /* VirtIO handleControlRequestStateChange: cmp w21, #3 (old) */
inline constexpr uint32_t kCrStateInDataDone =
    8; /* dataStageWriteCompletion: mov w8, #8; VirtIO: cmp w20, #8 */

/* tUSBDeviceConnectionSpeed: VirtIO getConnectionSpeed returns 2 (high speed); handleUSBConnectionDone treats
 * >= 3 as SuperSpeed (bcdUSB 0x320, EP0 packet 2^9). Full speed = 1 is inferred from the order, not read. */
inline constexpr uint32_t kSpeedFull = 1;
inline constexpr uint32_t kSpeedHigh = 2;
inline constexpr uint32_t kSpeedSuper = 3;

/* activateEndpoint(address, type, maxPacketSize, interval, pipeProperty): IOUSBDeviceController::activatePipeGated
 * passes getAddress, getType (USB numbering, 1 = isochronous in VirtIO's ioGated), getMaxPacketSize, getInterval,
 * getPipeProperty. */

/* AppleUSBDeviceNCMControl::start reads these with getProperty(key, plane, 3): itself and its parents, so the
 * controller can carry them. OSData of 6 bytes; all-zero means unset. */
inline constexpr uint32_t kNcmPropertySearch = 3;
inline constexpr char kDeviceMacKey[] = "device-mac-address";
inline constexpr char kHostMacKey[] = "host-mac-address";

/* Device description: readyForHost reads the controller's DeviceDescription property, creates the control request
 * tracker (this+488), runs createUSBDevice(dict) and registerService. Keys read there: vendorID, productID, deviceID, deviceClass,
 * deviceSubClass, deviceProtocol, manufacturerString, productString, serialNumber, ConfigurationDescriptors (array
 * of {Description, Attributes, MaxPower, Interfaces (array of function names), InterfaceAssociation}),
 * DefaultConfiguration. The family's own fallback is one configuration with the NCM function pair. */
inline constexpr char kDeviceDescriptionKey[] = "DeviceDescription";
inline constexpr char kConfigurationDescriptorsKey[] = "ConfigurationDescriptors";
inline constexpr char kInterfacesKey[] = "Interfaces";
inline constexpr char kNcmControlFunction[] = "AppleUSBNCMControl";
inline constexpr char kNcmDataFunction[] = "AppleUSBNCMData";

} // namespace malum::usbdev::abi
