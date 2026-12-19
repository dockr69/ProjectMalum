# MDSS/DP und SMB2351/USB-C-PD auf Q8B — Vertiefung

Datum: 2026-12-19. Fragen: (A) Wie ist der MDSS/DP-Block auf SC8280XP strukturiert, was braucht Malum, um
über UEFI-GOP hinaus Display zu fahren (inkl. CH7218A)? (B) Welche Rolle spielt der SMB2351, wo liegt die
USB-C-PD-Policy, und was braucht das dwc3/NCM-Gadget davon? Methode: Desk-Recherche gegen upstream-Linux
(torvalds/linux, master), Produktseiten/Foren; Abgleich mit bestehenden Notizen. **Keine Q8B-Hardware**;
alles ohne Board-Beleg ist als solche gekennzeichnet.

Evidenz-Tags: **[oss]** = upstream Linux (Pfad/URL), **[forum]** = Doku/Weile/Hersteller-Aussagen,
**[open]** = ungeklärt/abgeleitet.

Bestandsaufnahme (bereits abgedeckt, hier nicht wiederholt):
- Treiber-Verträge: `docs/research/2026-12-19-q8b-stock-macos-driver-contracts.md` §4 (CH7218A driverless,
  DP-Controller-Treiber nötig, SMB2351/ADSP-Alt-Mode-Summary).
- Hardware: `2026-12-19-q8b-hardware-inventory.md` §3/§4/§7/§10/§12 (SMB2351 ×2, CC/VBUS-Nets,
  pmic_glink-Mechanik, CH7218A).
- Firmware: `2026-12-19-q8b-firmware-uefi.md` (EBS, GOP überlebt, ADSP-Preload EL1).
- Pläne/Specs: `2026-12-17-q8b-display-gpu.md` (Firmware-DTB: MDSS0 0xae00000, DP ae90000/ae98000/ae9a000
  enabled), `2026-12-18-q8b-usb-ncm-design.md` (dwc3_dev/usbdev_q8b, qscratch-VBUS-Override, offene
  Type-C-Fragen).

---

## Teil A: MDSS/DPU + DisplayPort

### A0. Was ist bereits bekannt

Bekannt: MDSS0 @ 0xae00000, im Firmware-DTB sind die DP-Controller ae90000/ae98000/ae9a000 enabled;
GOP überlebt EBS und wird von `display_q8b.cpp` (Stage 3a) über IOBootFramebuffer genutzt; CH7218A ist ein
driverloser DP1.4→HDMI2.1-Converter; PureDarwin `sc8280xp_dpu.c` (nur X13s) ist die benannte Referenz.

### A1. Blockstruktur MDSS/DPU/DP auf SC8280XP

Alle Angaben aus `arch/arm64/boot/dts/qcom/sc8280xp.dtsi` + `drivers/gpu/drm/msm/dp/` (torvalds master) **[oss]**:

- **MDSS-Subsystem**: `display-subsystem@ae00000` (`qcom,sc8280xp-mdss`, Größe 0x1000), IRQ GIC_SPI 83,
  Interconnects `mmss_noc` MASTER_MDP0/MDP1 → `mc_virt` SLAVE_EBI1, SMMU SID 0x1000/Mask 0x402,
  Power-Domain `dispcc0` MDSS_GDSC, Reset `DISP_CC_MDSS_CORE_BCR`.
- **DPU**: `display-controller@ae01000` (`qcom,sc8280xp-dpu`), reg 0x8f000 + VBIF @ 0xaeb0000/0x3000,
  RPMh-Power-Domain `SC8280XP_MMCX`, OPPs 200–600 MHz, VSYNC-Clock 19,2 MHz assigned.
  Ports: intf0→dp0, intf1→dsi0, intf2→dsi1, intf4→dp1, intf5→dp3, intf6→dp2.
  Die SC8280XP-DPU ist **Version 8.0.0** (`DPU_HW_VER_800`, Katalog `dpu_8_0_sc8280xp`; 9 Interfaces,
  2×DSI, 4×DP — aus der Series „drm/msm/dpu: Introduce SC8280XP", 2022) **[oss]**.
- **Vier DP-Controller** (`qcom,sc8280xp-dp`), je 5 Reg-Regions (Defaults aus `dp_display.c`: ahb 0x0/0x200,
  aux 0x200/0x200, link 0x400/0xC00, pixel0 0x1000/0x400, + optional mst2/mst3link), MMCX-Domain,
  OPPs 162/270/540/810 MHz:

  | Controller | Basis | IRQ (local) | PHY |
  |---|---|---|---|
  | dp0 | 0xae90000 | 12 | `usb_0_qmpphy` (QMP_USB43DP_DP_PHY) |
  | dp1 | 0xae98000 | 13 | `usb_1_qmpphy` (QMP_USB43DP_DP_PHY) |
  | dp2 | 0xae9a000 | 14 | dediziert `mdss0_dp2_phy` @ 0xaec2a00 |
  | dp3 | 0xaea0000 | 15 | dediziert `mdss0_dp3_phy` @ 0xaec5a00 |

  Dedizierte DP-PHYs: `qcom,sc8280xp-dp-phy`, Power-Domain `SC8280XP_MX`. Display-Clock-Controller
  `dispcc0@af00000` **[oss]**.
- **SC8280XP-Spezifik (wichtig für Malum):** DP0/DP1 nutzen die Lanes **innerhalb** der USB43DP-QMP-Combo-PHYs,
  die sie sich mit USB SuperSpeed teilen (`usb_0_qmpphy@0x88eb000`, `usb_1_qmpphy@0x8903000`,
  `qcom,sc8280xp-qmp-usb43dp-phy`, Treiber `phy-qcom-qmp-combo.c`); nur dp2/dp3 haben dedizierte PHYs
  (`phy-qcom-edp.c`, `sc8280xp_dp_phy_cfg`). DP0/DP1 brauchen daher Alt-Mode-/Mux-Koordination mit USB-SS
  **[oss]**. Das erklärt die `USBx_CC_DIR`/`SBU_SW`-Nets aus dem Hardware-Inventar.
- Firmware-DTB aktiviert nur ae90000/ae98000/ae9a000 (dp3/aea0000 nicht) — passt zu „drei DP-Ausgänge"
  (2×USB-C + HDMI) **[oss]** + Inventar-Notiz.
- Kuriosum: `mdss1_dp0_phy@0x8909a00` / `mdss1_dp1_phy@0x890ca00` existieren im DTS (disabled), ohne
  mdss1-Subsystem-Knoten — Zweck unklar **[open]**.

### A2. Wie upstream Linux MDSS+DP auf SC8280XP hochfährt

Sequenz aus `drivers/gpu/drm/msm/dp/dp_display.c` + `dp_ctrl.c` (SC8280XP läuft generisch über
`msm_dp_desc_sc8280xp`; alle vier Controller `wide_bus_supported`) **[oss]**:

1. **Probe**: ioremap der 5 Regionen → `phy_get("dp")` → `phy_set_mode_ext(PHY_MODE_DP)` → Submodule
   aux/link/panel/ctrl/audio → HPD-IRQ (threaded) → Runtime-PM.
2. **host_init**: Core-Clock enable → `msm_dp_ctrl_reset` (`REG_DP_SW_RESET` set, ~1 ms, clear;
   `REG_DP_HW_VERSION` lesen) → IRQ enable → aux_init.
3. **HPD-Plug**: pm_runtime resume → AUX-Xfer-Freigabe → phy_init → DPCD-Caps lesen → LTTPR-Init →
   Link-Caps → EDID über DDC → Sink-Request → PSM D0 → vx/px-Reset.
4. **Modeset**: `phy_configure(lanes, link_rate, ssc)` + phy_power_on + OPP-Rate + Link-Klocks →
   `MAINLINK_CTRL` (Reset → Enable|FB_BOUNDARY_SEL) → `CONFIGURATION_CTRL` (LSCLK_DIV 1/4, ASSR, Lanes,
   Enhanced Framing, progressive, static Mvid, sync/async) → DPCD `DP_LANE_COUNT_SET` +
   `DP_LINK_BW_SET`/`DP_LINK_RATE_SET` + Downspread/Coding → **TPS1** (Clock Recovery: v-level/pre-emphasis
   via PHY + `DP_TRAINING_LANE0_SET`, Poll auf `MAINLINK_READY`), dann TPS2/3/4 (Channel Eq), pro LTTPR und
   DPRX, ≤5 Retries mit Rate-/Lane-Downshift → **Stream**: TU-Timing (`REG_DP_TU`,
   `REG_DP_VALID_BOUNDARY`/`_2`), `MISC1_MISC0`, Panel-Timing, Pixel-Clock, SDP via `MMSS_DP_SDP_CFG3`
   UPDATE_SDP.
5. **Sicherheits-Warnung** (Kommentar in `dp_display.c`): Auf glymur löst `PUSH_IDLE` gegen einen nie
   aktivierten Controller einen TrustZone-SOCCP/ADSP-Force-Stop und **stillen SoC-Reset** aus. Direkt
   relevant für Malums bounded-wait/Error-Path-Regeln: DP-Fehlerpfade dürfen nicht blind in Idle-State
   schreiben **[oss]**.

Voraussetzungen darunter (ebenfalls **[oss]**): `dispcc0`-Clocks (DP-Byte/Pixel/Core-Lanes), RPMh
(MMCX/MX-Collaps), Interconnect-BW-Vote (MDP→EBI1), SMMU-Kontext für den Scanout-Pfad.

### A3. Was ein Stock-macOS-Pfad braucht (bei vorhandenem `display_q8b.cpp`)

- **Unverändert**: macOS-Seite. Ein DPU-Scanout-Buffer speist denselben IOMFB-Pfad wie heute GOP;
  `display_q8b.cpp` liest aktuell nur `/chosen/malum-fb`. Es gibt **keinen** Apple-DP-Display-Treiber,
  den man reuseen könnte — die ganze DP-Kette müsste Malum selbst schreiben **[oss]** + Contract-Notiz §4.
- **Nötig** (in dieser Reihenfolge):
  1. MDSS-Power/Clock-Bring-up: dispcc0-Domain, RPMh-Votes (MMCX für DPU/DP0/DP1, MX für dedizierte PHYs),
     Interconnect-Vote — im EL2-Kontext ohne RPMh-Treiber neu zu implementieren **[open]**, wie tief UEFI
     die Domain bereits hochgefahren hat (siehe Gaps).
  2. DPU-Treiber für DPU 8.0.0 (Rev-Unterschiede zu den PureDarwin/X13s-Annahmen prüfen; X13s ist auch
     SC8280XP, also direkt übertragbar als Referenz) — Scanout + VBIF.
  3. DP-Controller-Treiber: Registersequenz aus A2. Für dp2 (dedizierte PHY, `phy-qcom-edp.c`-Logik) am
     einfachsten; dp0/dp1 zusätzlich QMP-Combo-PHY-Konfiguration (`phy-qcom-qmp-combo.c`) und
     Alt-Mode-Mux-Koordination — aber genau die sind mit USB SS geteilt und mit dem NCM-Gadget-Pfad
     kollisionsbehaftet.
  4. CH7218A: **kein Treiber** nötig (driverlos, Konfiguration über DP-AUX mit proprietärem Tool) —
     hostseitig nur „normale" DP-Sink-Bring-up **[forum]** + Contract-Notiz §4.
- **Realistischer Scope**: Drei Stufen — (1) GOP behalten (heute), (2) DPU-Scanout als echten
  Framebuffer statt GOP-Übernahme (ersetzt IOBootFramebuffer-Workaround), (3) nativer DP-Ausgang inkl.
  Link-Training. Stufe 2 ist der sinnvolle nächste Schritt (unabhängig von CH7218A/Alt-Mode), Stufe 3 ist
  der große Brocken.
- **Größtes Unbekanntes**: Ob ein Kext einen von UEFI bereits trainierten/aktivierten Link sicher
  reprogrammieren kann (UEFI-Zustand von MDSS-Clocks/RPMh/DP-Controller nach EBS; glymur-style TZ-Reset-
  Risiko bei falschen Idle-Writes) — ohne Board nicht klärbar **[open]**.

### Genuine gaps / nächste Recherche (A)

1. **Welcher DP-Controller treibt den CH7218A?** Schematic-Nets nennen „DP0_AUX", aber dp0 teilt
   `usb_0_qmpphy` mit USB-SS. Hypothese: dp2 (dedizierte PHY) → HDMI, dp0/dp1 → USB-C-Alt-Mode —
   unbestätigt; Schematic-Pin-Trace nötig (Inventar §11).
2. **MDSS-/Clock-/RPMh-/Interconnect-Zustand nach EBS**: Hat UEFI die dispcc0-Domain, RPMh-Votes und den
   DP-Controller in definiertem Zustand hinterlassen? Board-Messung/UEFI-Log nötig.
3. **Sicheres Reprogrammieren eines UEFI-trainierten Links** (größtes Unbekanntes, s.o.).
4. DPU-8.0.0-Rev-Differenz gegen PureDarwin-Referenz (X13s) bei Register-Offsets verifizieren.
5. Zweck der verwaisten `mdss1_dp*_phy`-Nodes im DTS **[open]**.

---

## Teil B: SMB2351 / USB-C-PD

### B0. Was ist bereits bekannt

Bekannt: SMB2351 ×2 (U41=USB-C0/J15, U42=USB-C1/J8) an SPMI mit CC1/CC2/VBUS/VCONN +
`USBx_CC_DIR`/`SBU_SW`-Nets; CC/PD-Policy läuft auf dem ADSP via pmic_glink-rpmsg
(`PMIC_RTR_ADSP_APPS`; Clients altmode/UCSI/power-supply; ADSP `charger_pd`-PDR treibt den SMB2351);
mainline hat nur die MFD-Hülle; `qcom_pmic_typec*` betrifft PM8150B/PMI632, nicht SMB2351; CH224D ist ein
separater driverloser PD-Sink für J11; NCM-Design flaggt „wer sourced nach UEFI VBUS", Orientierung und
pmic-glink-unavailable-at-EL2 als offen.

### B1. Rolle des SMB2351 auf Q8B und Wo die PD-Policy liegt

- **Identität**: SMB2351 = „fully programmable, integrated battery charger and system power manager" mit
  „integrated power train and USB PD support" für Dual-Cell-Akkus (Qualcomm-Produkseiten SMB2351/SMB2352)
  **[forum]**. QPNP-SPMI-PMIC: in `qcom,spmi-pmic.yaml` gelistet, `SMB2351_SUBTYPE 0x29` in
  `include/soc/qcom/qcom-spmi-pmic.h`, socinfo-ID `[41]="SMB2351"`; kommt auch auf SC8180X vor
  (Surface-Pro-X-Patches: `smb2351_2@pmic@2`, `smb2351_a@pmic@a`) **[oss]**. Kein öffentliches
  Datenblatt (NDA) **[open]**.
- **Policy-Lage**: Die CC/PD-/Alt-Mode-Policy ist **nicht** im Kernel, sondern in der ADSP-Firmware.
  Mainline-Belege:
  - `drivers/power/supply/qcom_battmgr.c`: Auxiliary-Treiber `pmic_glink.power-supply`, spricht den ADSP-
    `battmgr`-PDR über pmic_glink (`PMIC_GLINK_OWNER_BATTMGR`). Die `QCOM_BATTMGR_SC8280XP`-Variante
    (compatible `qcom,sc8280xp-pmic-glink`) exponiert nur `ONLINE` auf AC/USB-Psyches — d.h. der Kernel ist
    reiner Client, Lade-/PD-Entscheidung sitzt in ADSP-Firmware **[oss]**.
  - `drivers/soc/qcom/pmic_glink_altmode.c`: SC8280XP nutzt `USBC_NOTIFY_IND` (Opcode 0x16) mit
    `struct usbc_notify { port_idx, orientation, mux_ctrl (NO_CONN=0/USB3_ONLY=1/DP4LN=2/USB3_DP=3/
    TUNNELING=4), vid, svid, extended dp{pin_assignment(6b), hpd_state, hpd_irq} }`; Owner
    `PMIC_GLINK_OWNER_USBC_PAN`, `ALTMODE_PAN_EN=0x10`/ACK `0x11`. Der Kernel-Treiber **empfängt nur**
    ADSP-Notifications und setzt daraus `typec_switch` (Orientierung), `typec_mux` (z.B. PI3USB102),
    `typec_retimer` und `drm_dp_hpd_bridge` (HPD in den DP-Connector). Die eigentliche PD-/CC-/Alt-Mode-
    Policy-Engine ist closed-Source-ADSP-Firmware **[oss]**.
- **Konsequenz**: „Driverless" ist nur insofern wahr, als der ADSP die Policy übernimmt — aber der ADSP
  braucht dafür die komplette G-Link-Infrastruktur (rpmsg + smem + PDR/servreg + IPCC-Mailbox; in
  `sc8280xp.dtsi` als `ipcc: mailbox@408000` + glink-edge unter `remoteproc`/LPASS sichtbar) und das
  closed `adsp.mbn` **[oss]**. Unter Malum (EL2, kein ADSP-Stack) ist dieser Pfad heute nicht nutzbar.

### B2. Was upstream Linux macht (und was nicht)

- **SMB2351-Driver existiert nicht funktional**: mainline kennt `qcom,smb2351` nur als MFD-Kompatibilitäts-
  Eintrag in `qcom,spmi-pmic.yaml` (Erkennung, keine Funktionstreiber) **[oss]**. `qcom_smbx.c` ist
  pmi8998/pm660 (ältere Generation), `qcom_smbb.c` die SMB13xx-Familie — beides **nicht** SMB2351 **[oss]**.
  Ein downstream-Qualcomm-SMB2351-Treiber ist in der Suche nicht aufgetaucht; Existenz unbestätigt
  **[open]**.
- Der funktionsfähige Weg ist der ADSP-Pfad (B1): `pmic_glink` + `qcom_battmgr` + `pmic_glink_altmode`
  **[oss]**.
- `qcom_pmic_typec*` (TCPC-Treiber) gilt für PM8150B/PMI632, nicht SMB2351 — bestätigt durch Binding-
  Struktur (`qcom,pmic-typec.yaml` unter SPMI-PMIC) **[oss]**.

### B3. Was der Malum-NCM-Pfad (dwc3_dev/usbdev_q8b) vom SMB2351/PD braucht

Für HS-NCM (USB 2.0, Gadget = Mac-seitig Device) **[abgeleitete Analyse, als [open] markiert]**:

- **Streng nötig ist SMB2351/PD nicht**, wenn zwei Bedingungen gelten:
  (a) Der Mac sourced VBUS — dafür muss die Q8B-Board-Seite CC als **Rd (UFP/Sink)** präsentieren;
  (b) dwc3 sieht eine Session — der vorhandene qscratch-Override (`QSCRATCH_HS_PHY_CTRL 0x10` Bits 20
  `UTMI_OTG_VBUS_VALID` + 28 `SW_SESSVLD_SEL`, `SS_PHY_CTRL 0x30` Bit 24 `LANE0_PWR_PRESENT`) umgeht die
  Session-Erkennung software-seitig.
- **Risiko**: UEFI hat den SMB2351 vermutlich im DFP/Source-Mode hinterlassen (Board war EDL-/Lade-Logik).
  Wenn die Q8B dann VBUS in einen Mac-Port schickt, der selbst sourcing ist → **DFP-DFP-Konflikt**. Der
  NCM-Design-Test „erst über USB-C-Power-Meter verbinden" deckt genau das ab.
- **Unbekannt**: Default-CC-Verhalten des SMB2351 nach Reset / nach UEFI-Handover — ohne öffentliches
  Registerprofil nicht direkt per SPMI setzbar **[open]**.
- **Alternativen** (Reihenfolge Aufwand):
  1. Nichts tun und hoffen, dass UEFI/Reset den Port als Sink belässt — per Power-Meter verifizieren.
  2. ADSP-Pfad nachbauen (G-Link/rpmsg/PDR/IPCC + closed `adsp.mbn`) — groß, closed, EL2-Fragen **[open]**.
  3. Eigenen SPMI-Treiber für SMB2351 — blockiert durch fehlendes öffentliches Registerprofil **[open]**.
  4. Hardware-Seitigkeit: CH224D (J11) ist nur Power-In, nicht für J15/J8; CC_DIR/SBU-SW-Nets könnten
     externe Mux-Steuerung erlauben — Schematic-Check nötig.

### Genuine gaps / nächste Recherche (B)

1. **SMB2351-Zustand nach UEFI-Handover** (Mode: DFP vs. UFP, CC-Pulls, VBUS) — Board-Messung mit
   Power-Meter/Logic-Analyzer an CC.
2. **Default-CC-Verhalten nach Reset** — unklar ohne Datenblatt; Datenblatt-Anfrage/NDP-Kanal oder
   Reverse-Engineering via SPMI-Sniffing unter Linux (SPMI-Trace gegen `pmic@2`/`pmic@a` auf einem
   SC8280XP-Board, z.B. X13s) ist der realistische Weg.
3. **Existenz eines downstream SMB2351-Funktionsdrivers** (Qualcomm-CSD/CodeLinaro-Archiv) verifizieren.
4. **ADSP-Policy-Interoperabilität unter EL2**: Ob `adsp.mbn` überhaupt ohne EL1-Start/UEFI-Preload
   konsistent läuft (Firmware-Notiz: ADSP-Preload passiert bei EBS im EL1-Pfad) — Board-Experiment.
5. Genaue Net-Zuordnung `USBx_CC_DIR`/`SBU_SW` → welcher Mux/Mechanismus schaltet CC-Seite und DP-Lanes
   (Inventar §11 + Schematic).

---

## Quellen (Auswahl)

- `arch/arm64/boot/dts/qcom/sc8280xp.dtsi` (torvalds/linux master) — MDSS/DPU/DP/USB/SPMI/IPCC-Nodes.
- `drivers/gpu/drm/msm/dp/dp_display.c`, `dp_ctrl.c` — Probe-, Bring-up-, Link-Training-Sequenzen;
  `msm_dp_desc_sc8280xp`; glymur-PUSH_IDLE-Warnung.
- `drivers/gpu/drm/msm/dpu/dpu_hw_catalog` / SC8280XP-Serie (2022) — DPU 8.0.0, `dpu_8_0_sc8280xp`.
- `drivers/phy/qualcomm/phy-qcom-qmp-combo.c`, `phy-qcom-edp.c` — QMP-USB43DP-Combo- und dedizierte
  SC8280XP-DP-PHYs.
- `drivers/power/supply/qcom_battmgr.c`, `drivers/soc/qcom/pmic_glink*.c` — ADSP-Policy-Architektur.
- `Documentation/devicetree/bindings/mfd/qcom,spmi-pmic.yaml`, `include/soc/qcom/qcom-spmi-pmic.h` —
  SMB2351-Erkennung (MFD-only).
- Qualcomm-Produkseiten SMB2351/SMB2352 **[forum]**.