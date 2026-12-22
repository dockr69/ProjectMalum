# Q8B: WindowServer is on the AirPlay receiver's critical path, and a CPU-only route exists (2026-12-22)

The goal is an AirPlay receiver on the TV, with HDMI sound, under stock macOS. This note records what the
multi-user QEMU run of 26B131 (2026-12-19/20, `malum-nvme.img`) shows about it, and the shortest route to a
running WindowServer on the Q8B without an A690 Metal driver.

## Evidence from the QEMU run [qemu]

The unified log of the run was read on the host: the Data volume of the image mounted read-only, its
`/private/var/db/diagnostics` and `/private/var/db/uuidtext` copied into a `.logarchive`, with an
`Info.plist` (OSArchiveVersion 6, oldest/end time references) rebuilt from the guest's `timesync` records.
`log show --archive` then reads all three boots (about 4 million lines).

- **WindowServer never started, on purpose.** `malum-xlate/build_nvme_image.py` disables
  `com.apple.WindowServer` ("crash-loop without the GPU bundle"). loginwindow, corebrightnessd, apsd and
  PerfPowerServices fail their `com.apple.windowserver` look-ups.
- **The AirPlay service runs but waits for a user.** `AirPlayXPCHelper` starts, registers
  `com.apple.airplay.receiver.services`, then loops on `CUPairingManager: TargetUserSession, but no console
  user?` and `Get paired peers failed: NSXPCConnectionInvalid` (`com.apple.PairingManager` is absent without a
  login session). It also logs `Ignoring known network profile monitoring on VirtualMachine`.
- So the receiver needs a console user session, which needs loginwindow, which needs WindowServer.
  **WindowServer is required for the goal, not an optimisation.**

## The CPU route in the upstream Metal plug-in (origin/main `malum-metal/MalumV3DMetal.m`)

In WindowServer the plug-in composites on the CPU unless its V3D engine context comes up:

- `-initWithAcceleratorPort:options:` sets `useHwBo = 0` for WindowServer, opens the accelerator, and calls
  `malum_probe_gpu` (`v3d/iokit_probe.h`): selector `MALUM_GPU_INFO` (0) must return a full `MalumGpuInfo` with
  `ver == 71`, `iprev != 0`, `total_qpus != 0`, and `MALUM_QUERY_QUEUE` (15) six words.
- The engine context (`malum_initialize`) and display-directed swaps (`MALUM_ENABLE_DISPLAY_SWAPS`, 19) are
  skipped with `MALUM_CPU_ONLY` and simply stay off when the kernel refuses them.
- The display comes from `renderer/display.h`: `MALUM_FRAMEBUFFER_INFO` (9) for the mode, memory type
  `MALUM_FB_PRIMARY + plane` (0xFB00..) mapped with `IOConnectMapMemory64`, and optionally
  `MALUM_FRAMEBUFFER_VA` (10; a refusal only leaves the GPU address unset).
- Upstream ran the Pi 5 desktop this way ("CPU-coherent 2D Metal compositor", `docs/MACOS-27-PI5-PORTING-GUIDE.md`).

## Proposed Q8B step (not built yet)

A display-only accelerator in the Q8B kext, publishing what the plug-in matches (the `RavynV3DAccelerator`
properties, to be copied from the upstream kext) and answering only: `MALUM_GPU_INFO` (a CPU-only identity
that passes the probe), `MALUM_QUERY_QUEUE`, `MALUM_FRAMEBUFFER_INFO` and the `MALUM_FB_PRIMARY` memory types
backed by the GOP framebuffer; every other selector returns `kIOReturnUnsupported`. The NVMe image then ships
`RavynV3DMetal.bundle` and leaves WindowServer enabled. This is testable in QEMU first (ramfb GOP), and gives
loginwindow, a console user and with it the AirPlay receiver's session, independent of the A690 work (R8).

Open questions for that step: which further selectors WindowServer's CPU compositor reaches in practice
(`CREATE_BUFFER`/`SYNC_BUFFER`/`IMPORT_SURFACE` appear in shared paths), whether the plug-in must be told
`MALUM_CPU_ONLY` (launchd environment of the WindowServer job), and the frame rate a CPU compositor reaches
on the SC8280XP's Cortex-X1/A78 cores at 1080p (the decoded AirPlay video is the main load).

## What gates the receiver itself (host macOS 27.2 26B118, disassembled with lldb)

`-[APRKStreamRenderingManager isAirPlayReceiverSupported]` (AirPlayReceiverKit) caches, once:

    APSIsVirtualMachine() ? IsAppleInternalBuild() : APSSystemSupportsWiFiUDM()

- `APSSystemSupportsWiFiUDM` (AirPlaySupport) returns 1 unconditionally.
- `APSIsVirtualMachine` (AirPlaySupport, `__APSIsVirtualMachine_block_invoke`) reads the sysctl
  `kern.hv_vmm_present`; when it is non-zero the answer is "virtual machine" **unless the AirPlay setting
  `useWiFiAndAWDLOnVirtualMachine` (`APSSettingsGetInt64`, CFPreferences domain `com.apple.airplay`, with
  `com.apple.coremedia` for some keys) is non-zero**, which clears it.
- Malum runs as a VirtualMac and AirPlay already logs `Ignoring known network profile monitoring on
  VirtualMachine` in QEMU, so the receiver is off as shipped (no internal build).
- `APSSettingsCopyValueEx` does not read the setting in the calling process: outside the three menu-bar keys it
  asks `com.apple.AirPlayXPCHelper` (`CopySetting`), which runs as root. A value in the user's own
  `com.apple.airplay` domain is therefore ignored; it has to be in `/Library/Preferences/com.apple.airplay.plist`.

## Why WindowServer stalls in the QEMU runs (2026-12-22)

Two 40-minute QEMU runs with `malum_ws_cpu=1` (the second with upstream's `AppleFairplayTextCrypter::start`
stub, 1d801f4) had WindowServer and loginwindow running with no crash and no log of their own, and no process
opened the accelerator. A LaunchDaemon that ran `sample` and `spindump` four minutes after boot showed the
WindowServer main thread waiting for an XPC reply forever:

    WSInitialize -> __WSCAWindowServerInitialize_block_invoke -> +[CAWindowServer serverWithOptions:]
      -> -[CAWindowServerDisplayExternalSyncManager _init] -> -[DisplayExternalSyncObserver startObservingSSAMDevices]
      -> +[TSSyncEntityManager sharedSyncEntityManager] -> -[TSXDaemonServiceClient getSyncEntityManagerProxy]
      -> xpc_connection_send_message_with_reply_sync

The service is `com.apple.timesync.expositor` (clocksyncd). clocksyncd ran but sat idle in its run loop, and the
kernel logged `IOTimeSyncFamily: Timeout waiting for timesync node to match`. IOTimeSyncClockManager derives its
clock from the primary IOEthernetInterface; these runs had no Ethernet (no `--eth-crossover`), and upstream
registers a stub en0 on the Pi 5 for this reason (`eth_registry.cpp`, `register_timesync_ethernet_stub`). In
the QEMU run with the crossover Ethernet, IOTimeSync created its local clock port. On the board, eth_q8b's en0
plays that part; if Ethernet does not come up, WindowServer would stall the same way.

The stall is inside `WSInitialize`; in these runs no process opened the accelerator.

## AirPlay receiver under Malum in QEMU (2026-12-22, run 5)

With the crossover Ethernet (`--eth-crossover`), the `AppleFairplayTextCrypter::start` stub, the plug-in built
with `MALUM_CPU_COMPOSITOR=1` (820c0fa), auto-login `malum` and both AirPlay keys (`airplay_on_vm(data, "malum")`):

- WindowServer opened the accelerator, mapped the GOP framebuffer and ran for more than 10 minutes without exiting
  (the run before, without the placeholder, aborted after 5 minutes in MPSLibrary). It asked for
  `sum_rgba_columns` and `sum_rgba_rows` and got placeholder pipelines.
- The session came up: Dock, Finder and ControlCenter ran, user-session processes (uid 501) opened the accelerator.
- ControlCenter logged `[AirPlayReceiverKit] isAirPlayReceiverSupported: yes`, `Starting receiver server` and
  listened on TCP 7000.

Not tested in QEMU: a sender connecting (QEMU's network here is the crossover link between the two TC956x ports,
not the LAN). Selectors 2, 8, 10 and 19 are still answered `kIOReturnUnsupported` without visible harm.

## Proven in a macOS VM (2026-12-22)

A macOS 27.2.1 (26B131, the build Malum runs) guest in UTM on Apple silicon (Virtualization.framework,
`hw.model VirtualMac2,1`, `kern.hv_vmm_present 1`), bridged to the LAN, one logged-in user:

| `/Library/Preferences/com.apple.airplay` `useWiFiAndAWDLOnVirtualMachine` | `com.apple.controlcenter` `AirplayReceiverAdvertising` | ControlCenter on TCP 7000, `_airplay._tcp` advertised |
|---|---|---|
| absent | 3 | no |
| 1 | absent (default, Current User) | no |
| 1 | 3 (Allow AirPlay for: Everyone) | yes |

With both set, an iPhone and a Mac mirrored to the VM with picture and sound (ControlCenter held the sessions,
`fairplaydeviceidentityd` ran). Each row was switched back and forth with only AirPlayXPCHelper and ControlCenter
restarted. The advertising key works from the user's plain domain as well as the ByHost one that System Settings
writes, so an image can set it before the board's hardware UUID is known.

`build_nvme_image.py --airplay-on-vm` writes the first key and, with `--account`, the second for that user.

Further runs in the same VM:

- **Sound into a third-party driver.** With upstream's `MalumNullAudio.driver` (an AudioServerPlugIn, built
  from `malum-audio/null`) installed and set as the default output, the receiver's sound went into it: a test
  build that logs the WriteMix peak once a second read 0 before mirroring and 0.9 to 1.1 while music played from
  the sender (ControlCenter's `APReceiverAudioSessionRealTime`). An HDMI driver of the same kind behind it is all
  the sound path on the Q8B still needs.
- **No interaction after boot.** With auto-login (`autoLoginUser` plus `/etc/kcpassword`, the same files
  `build_nvme_image.py --account --kcpassword` writes; `sysadminctl -autologin set` left out kcpassword here), the
  VM logged in on its own and ControlCenter listened on TCP 7000 22 s after boot; mirroring with sound worked
  without touching the VM. The null driver stayed the default output across the reboot.
- **CPU.** While a vertical video (about 1167x2074) was mirrored, WindowServer used 58 % of one core and
  ControlCenter 4 %. The VM reports hardware H.264 and HEVC decode (`VTIsHardwareDecodeSupported`), so this does
  not show decode cost; on the M4 Max host VideoToolbox also decoded in hardware with the hardware decoder
  disabled in the decoder specification. As a bound, ffmpeg's software decoders on one M4 Max core took 14 %
  (H.264) and 25 % (HEVC) of real time for a noisy 1920x1080 60 fps 8 Mbit/s clip; a Cortex-X1/A78C core is
  roughly 2 to 2.5 times slower, so decode should fit in under one of the Q8B's eight cores. CPU compositing in
  WindowServer is the larger unknown.

- **No GPU, no WindowServer.** With the VM's display device removed, `MTLCopyAllDevices()` returned no device
  and WindowServer aborted at start, every time launchd restarted it: `abort()` in SkyLight
  `__WSSystemCanCompositeWithMetal_block_invoke` <- `activate_compositor_default` <- `WSCompositorActivateDefault`
  <- `WSInitialize`. No login, no ControlCenter, no receiver. macOS 27 has no software compositor of its own, so a
  Metal device (on the Q8B, the upstream plug-in over `q8b_cpu_accel`) is required, not optional. In the first Malum QEMU
  run with `malum_ws_cpu=1` WindowServer neither aborted nor logged anything, so it stalled before or at this
  check rather than failing it.

Differences that remain between this VM and Malum on the Q8B: the VM has Apple's paravirtual Metal GPU, Malum's
WindowServer composites on the CPU; and the VM's network is Virtualization.framework's, Malum's the TC956x.
