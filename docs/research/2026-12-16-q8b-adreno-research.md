# Q8B / Adreno 690 research notes (web, 2026-12-16)

Research evidence collected online for the Radxa Dragon Q8B port design
(`../superpowers/specs/2026-12-16-radxa-dragon-q8b-port-design.md`). This is a record of what was
found, not active guidance. Sources fetched 2026-12-16.

## 1. PureDarwin X13s (same SoC, same GPU)

Source: https://puredarwin.org/handbook/targets/sc8280xp-x13s.html and
https://puredarwin.org/handbook/drivers/gpu.html

- PureDarwin 2026.12 was released 2026-12-13; the ThinkPad X13s (SC8280XP,
  Adreno 690) is its only arm64 board image. Built on Darwin 25.5.
- `PDDRMmsm` matches `qcom,adreno` and is documented as "PureDarwin's own,
  clean room": an independent implementation of the Linux msm interface for
  Mesa's freedreno, including DPU display on the SC8280XP. The clean-room
  status answers the licensing question the design doc left open ("licensing
  to be checked before any code is reused") — there is no copied Linux code
  to license, though the interface behaviour is still the reference.
- The Adreno 690 runs OpenGL through freedreno and Vulkan through turnip;
  SuperTuxKart runs with `--render-driver=vulkan` through MoltenVK and
  PureDarwin's Metal. A bring-up write-up exists at
  `src/Kernel/Extensions/PDDRMmsm/spec/a690-sc8280xp-bringup.md` in their tree.
- Driver history: started on MSM8916 (Adreno 306; initial design by Jonathan
  McAvin/Vali), extended to the Adreno 690 by Joseph Diragi (TheNightman),
  who maintains the X13s port. "freedreno came first and turnip followed".
- Boot flow closely parallels Malum Stage 1: UEFI loads `\EFI\BOOT\BOOTAA64.EFI`
  (an xnu-loader build), which hands the kernel `board.dtb` from the stick.
  `IOGOPFramebuffer` exists there too, matching the Stage 3a scanout plan.
  Display driver is opt-in via `pdmsm=1 pdmsmfb=1` boot args.
- Known issue relevant to Malum: "the collection is full" — with the display
  driver the kexts ran past the room below the kernel, so other board drivers
  were left out of that collection. Kext collection size is a real constraint.
- No audio or Bluetooth on the X13s yet.

## 2. Q8B Linux status (board facts for Stage 1b/2)

Sources: https://srx.pages.srx.digital/srx-nixos-hardware/devices/radxa-dragon-q8b.html ,
https://patchwork.ozlabs.org/project/linux-pci/cover/20261029-q8b-dts-v4-0-e8e7438f5545@radxa.com ,
https://forum.radxa.com/t/armbian-26-11-new-linux-7-3-images-for-radxa-dragon-q6a-q8b/31831

- srx-nixos-hardware runs the Q8B in a lab (kernel 7.3.4 `-dev` image from
  NVMe). Verified on hardware: USB (3x xHCI), 2x 2.5 GbE (Toshiba TC956X,
  tested at 1 Gbit/s), GPU (Vulkan/OpenGL via Turnip, OpenCL via rusticl),
  HDMI, USB-C DisplayPort, audio, TPM 2.0, video decode, fan, NPU (QAIRT).
- Open issue there: GPU recovery after a GPU hang — their GMU start-timeout
  change (upstream since 7.3) does not fix it. Expect the same class of issue
  in a Malum GPU bring-up.
- The board DTS series is at **v4 (2026-10-29, Xilin Wu/Radxa, Tested-by
  Qualcomm)**, not the v1 (2026-09-01) the design doc cites. Not yet merged.
  v4 notes worth carrying into the port:
  - TC9563 PCIe switch power control: config-space reads to powered-off
    downstream ports raise an Arm SError instead of an all-ones response and
    block boot; a PCI OF change skips those reads. Malum's Stage 2 PCIe work
    must not probe disabled TC9563 functions.
  - Onboard HDMI is a Chrontel CH7218A DP 1.4 -> HDMI 2.1 converter with its
    own firmware; no host-side configuration needed.
  - PCIe ECAM and 64-bit memory windows live in the shared SC8280XP DTSI for
    all five controllers.
  - Both regular and EL2 device tree build targets exist upstream.
- Armbian 26.11 (2026-11-20) ships Linux 7.3 images for the Q8B; the board is
  part of Armbian's Qualcomm enablement effort.

## 3. Adreno 690 open-source stack (Stage 3b feasibility)

Sources: https://docs.mesa3d.org/drivers/freedreno.html ,
https://www.phoronix.com/news/Linux-6.5-MSM-Adreno-A690 ,
https://www.phoronix.com/news/Mesa-25.1-Turnip-ARM64-Default ,
https://www.collabora.com/news-and-blog/news-and-events/mesa-on-android-how-we-brought-turnip-skiavk-and-cuttlefish-to-ci.html

- Kernel side: msm DRM driver support for the Adreno 690 landed in Linux 6.5
  (~200 lines beyond the existing a6xx support, contributed via Linaro).
- The 690 is `a6xx_gen4` in Mesa (`freedreno_devices.py`, chip ID
  `0x06090000`, no-speedbin fallback `0xffff06090000`). Turnip on A6xx is
  officially Vulkan 1.3 conformant (Khronos), and turnip is a default
  aarch64 Mesa driver since Mesa 25.1. The ecosystem backing is mature.
- Concrete firmware artifacts for SC8280XP (from an Android-side write-up of
  the same stack, https://github.com/vahiru/gaokun-android/blob/main/docs/dev/gpu-turnip.md):
  - Zap shader: `qcom/sc8280xp/.../qcdxkmsuc8280.mbn`, declared in the DT
    `gpu@3d00000` node's `zap-shader` subnode. This is the signed microcode
    the GPU needs to leave safe mode — the TrustZone SCM path in Stage 3b.
  - GMU firmware `qcom/a660_gmu.bin` and SQE firmware `qcom/a660_sqe.fw`
    (the 690 uses a660-series GMU/SQE firmware).
  - GPU has 8 OPPs, 270–690 MHz.
- Gentoo HCL note: video acceleration on the X13s needs the proprietary
  `qcvss8280.mbn` blob for the VPU — relevant only if Malum ever wants the
  video engine, not for graphics.

## Consequences for the design doc

1. Sources section: update the DTS reference from v1 to v4 (2026-10-29).
2. Stage 3b: the PureDarwin entry can change from "prior art to study,
   licensing to be checked" to "clean-room reference confirmed; bring-up
   write-up exists at PDDRMmsm/spec/a690-sc8280xp-bringup.md".
3. Stage 2 (PCIe): add the TC9563 SError hazard — skip config reads to
   disabled downstream-port functions.
4. Stage 3b firmware list: name `qcdxkmsuc8280.mbn` (zap), `a660_gmu.bin`,
   `a660_sqe.fw` instead of generic "GMU firmware, zap shader".
5. New risk note: kext collection size (PureDarwin ran out of room below the
   kernel with the display driver enabled).