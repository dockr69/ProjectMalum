# Radxa Dragon Q8B — hardware inventory from the schematic

Datum: 2026-12-19. Frage: welche Hardware ist auf dem Board wirklich verbaut, und wie ordnen sich die
physischen Ports zu Controllern/Phy?s zu? Quelle: Radxa-Schaltbild **v1.30**
(`https://dl.radxa.com/dragon/q8b/hw/radxa_dragon_q8b_schematic_v1.30.pdf`, 50 Seiten, Titelblatt-Datum
22.06.2026, abgerufen 2026-12-19) plus die offizielle Produktseite
`https://docs.radxa.com/en/dragon/q8b` (ebendatum). Keine Board-Messungen, keine Q8B-Hardware-Verifikation.

Evidenz-Tags: **[sch pN]** = Schaltbild v1.30, Seite N; **[docs]** = Radxa-Produktseite;
**[dts]** = Linux-/Armbian-Device-Tree-Fakten aus frueheren Notizen; **[open]** = ungeclaert.
Seitennummerierung: PDF-Seite N entspricht gedrucktem Sheet N fuer N >= 4; das Blockdiagramm ist
PDF-Seite 3 (gedrucktes Sheet 2), das Inhaltsverzeichnis PDF-Seite 2; die im Inhaltsverzeichnis
gelistete Power-Tree-Seite ("Power Tree(delete)") fehlt im PDF.

## 1. SoC und Speicher

- Qualcomm SC8280XP ("Snapdragon 8cx Gen 3"): 4x Kryo Prime @ 3.0 GHz + 4x Kryo Gold @ 2.4 GHz,
  Adreno 690 GPU, Hexagon NPU (29+ TOPS), 5 nm **[docs]**, **[sch p3]**.
- LPDDR4X, angeloetet: vier 32-Bit-Chips auf EBI0..EBI7 (128-Bit-Bus, 8x16-Bit-Kanaele), bis 32 GB,
  bis 4266 MT/s **[docs]**, **[sch p16-19]**, **[sch p3]**. Kein SO-DIMM.
- Der SoC ist der einzige Rechenkern; GPU, NPU, ISP und Modem sind on-die. Es gibt keine zusaetzliche
  Grafikkarte ueber PCIe.

## 2. Storage

- **UFS 3.1 Gear4 x2 auf Modul-Steckverbinder** (Buchse, nicht angeloetet) **[docs]**, **[sch p38]**.
- **SPI NOR** MX25U51245G (512 Mbit) angeloetet, liegt auf demselben Blatt wie die Boot-Straps (S. 35)
  **[sch p35]**; QSPI-Schnittstelle zum SoC **[sch p3]**.
- **microSD/TF-Slot** auf SDIO 3.0 (`SDC2_CLK/CMD/DATA0..3`) **[docs]**, **[sch p38]**, **[sch p3]**.
- **2x M.2 M-Key 2280**: PCIe 3.0 x4 und PCIe 3.0 x2 **[docs]**, **[sch p40-41]**, **[sch p3]**.
  Auf S. 40/41 zusätzlich `JW7107S` (Lastschalter) und `NVME2_3V3`-Rails **[sch p40-41]**.

## 3. Power-Tree

- Eingänge: USB-C 20 V (J11); der PD-Sink **CH224D** verhandelt CC/PD und schaltet den 20-V-Rail durch
  **[docs]**, **[sch p44]**; oder Power-Header 12-20 V mit externem Power-Button **[docs]**.
- 12 V -> 5 V DC/DC -> Peripherie-Rails 5 V / 1.8 V / 3.3 V ueber DC/DC+LDOs **[sch p3]**.
- **PMC1010H x2**: 12 V -> 8.4 V "HIGH Transient current"-Rail fuer VPH_PWR **[sch p3]**, **[sch p33-34]**.
- PMIC-Stack (SPMI): **PMK8280**, **PMR735A**, **2x PMC8280**, **PMC8280C** **[sch p21-31]**, **[sch p3]**.
- **SMB2351 x2** (U41 fuer USB-C0, U42 fuer USB-C1): CC1/CC2, VBUS, VCONN, SPMI-gesteuert; zusaetzlich
  `USBx_CC_DIR`, `USBx_SBU_SW_SEL/OE_N`, `SMB2351_CHG_EN`, `SHIP_CTRL`, `BAT_FET_CTRL` **[sch p32]**, **[sch p36]**.
- RTC-Batterie-Connector (2-Pin, 1.25 mm) **[docs]**; auf S. 35 mit `BAT_SEN`, `BATT_ID`, `BATT_THERM`,
  `BAT_FET_CTRL` **[sch p35]**.
- Power-Button und **EDL-Button** **[docs]**; Boot-Straps auf S. 35: `BOOT_CONFIG`, `APPS_BOOT_FROM_ROM`,
  `RCM_MARKER1`, `AUTO_PWR_ON`, `PHONE_ON_N`, `PIRQ_N` **[sch p35]**.
- USB-A-VBUS-Schalter U20/U24/U25 mit `USB2_HOST_EN`/`USB3_HOST_EN` aus dem PMIC **[sch p42]**, **[sch p33]**.

## 4. USB — physische Port-Zuordnung

| Physischer Port | Connector | Controller / Hub | Signale | Quelle |
|---|---|---|---|---|
| USB-C0 (EDL/ADB-Port) | J15, TYPEC_24P_SMD | SoC `usb_0` @ `0xa600000` | `USB0_HS_DM/DP`, `USB0_SS` TX/RX, `USB0_DP_AUX`, CC via SMB2351 U41 | [sch p36], [sch p3] |
| USB-C1 | J8, TYPEC_24P_SMD | SoC `usb_1` @ `0xa800000` | `USB1_HS_DM/DP`, `USB1_SS` TX/RX, `USB1_DP_AUX`, CC via SMB2351 U42 | [sch p36], [sch p3] |
| 2x USB-A 3.2 Gen2 | J13, Dual-Stack-Connector | SoC-SS-Lanes `USB2_SS`/`USB3_SS` + HS `USB2_HS`/`USB3_HS` | oberer Port `USB3_*`, unterer Port `USB2_*` | [sch p42], [docs] |
| 2x USB-A 2.0 | J14, Dual-Connector | Hub **CH334F** (U40), Upstream `USB2_AP_N/P_E` | `USBDEV1_*`, `USBDEV2_*` -> J14 | [sch p42], [sch p39], [docs] |
| USB-C Power-In | J11 | CH224D PD-Sink | nur Strom, keine Daten | [sch p44], [docs] |

- Das Blockdiagramm nennt USB-C0 zusaetzlich als **ADB/EDL-Port** ("ADB/EDL USB3.0*1 Comb with DP")
  **[sch p3]**; das ist der Flash-/Recovery-Pfad fuer EDL.
- J15 fuehrt Connector-Nets `USBC0_*`, J8 fuehrt `USBC2_*`; welche Board-Beschriftung (Silkscreen)
  USB-C0/USB-C1 entspricht: **[open]**.
- Controller-Mapping der USB-A-SS-Ports: die Netze `USB2_SS`/`USB3_SS` deuten auf den Multiport-Controller
  `usb_2` (`0xa400000`, host-only, **[dts]**); nicht board-verifiziert: **[open]**.
- ESD-Bausteine ESD5311N / ESD5451N an allen USB-Datenleitungen **[sch p42]**, **[sch p44]**, **[sch p36]**.
- Der CH334F-Hub hat vier Downstream-Ports; nur zwei werden auf J14 gefuehrt, die restlichen Nets
  (`USB4_HS_*`, `USB5_HS_*`) gehen auf das SoC-Pinblatt (S. 11) zurueck — Verwendung: **[open]**.

## 5. Ethernet

- 2x 2.5GbE RJ45 (HRK1_1B71PG5Z, mit Magnetics/LEDs), je ein **QEP8121**-PHY **[sch p47-48]**, **[docs]**.
- Die PHYs haengen an einem **QPS615** (TC956x) PCIe-Switch/MAC-Block auf PCIe Gen3 x2 des SoC
  **[sch p45-46]**, **[sch p3]**; Details und Treiberfragen in
  [2026-12-18-q8b-tc956x-ethernet.md](2026-12-18-q8b-tc956x-ethernet.md).
- `ETH1_WOL`/`ETH2_WOL`, `PHYAD432`, `QCA0_MODE*` straps auf S. 47-48 **[sch p47-48]**.

## 6. PCIe-Topologie und Expansion

- Upstream-Lanes des SoC: x4 -> M.2 M-Key #1; x2 -> M.2 M-Key #2; x2 -> QPS615; x1 -> M.2 E-Key (WiFi)
  **[sch p3]**, **[sch p40-41]**, **[sch p39]**.
- QPS615-Downstream: 2x QEP8121 (Ethernet), **Raspberry-Pi-FPC-Connector** (PCIe x1) und
  **I-PEX-Connector** (PCIe x2) **[sch p3]**, **[sch p45-46]**, **[sch p49]**; exaktes Lane-Mapping
  FPC/I-PEX <-> Switch: **[open]**.
- **50-Pin-B2B-Connector** (PCIe / MIPI CSI / I2C) **[docs]**; auf S. 45 als "500PIN"-Symbol mit
  `MODE00..05`, `GPIO00..06`, `M3RSTSEL` **[sch p45]**.
- **I-PEX-Connector** mit `CSIIX4` -> SoC MIPI CSI 4-Lane (Kamera-Pfad) **[sch p49]**, **[sch p3]**.
- **M.2 E-Key 2230** fuer WiFi 6E / BT 5.3: PCIe x1 + BT-HCI-UART (`BT_HCI_UART_*`), `COEX1..3`,
  PCM (`AP_PCM_IN/OUT`), `CLKREQ0/1`, `M2_WAKE`, `BT_M2_EN` **[sch p39]**, **[docs]**.
  Fitted card: MediaTek MT7925 (owner). The DT `wlan-connector` also routes the slot's USB 2.0 to port 2 of
  hub@3 (usb1a86,8091) on `usb@a400000` and its UART to a GENI serial port **[dts]**.
- On-Board-Bausteine in den PCIe-Blättern: `PI6CBF18501ZLAIEX` (Clock-Buffer/Mux), `SY8892E`,
  `JW7107S` (Lastschalter), `QPS615_CORE` **[sch p46]**.

## 7. Display

- **HDMI 2.1 Type-A** ueber **CH7218A** (DP-4-Lane-zu-HDMI-Converter) vom SoC `DP 4LANE`;
  `HDMI0_HPD`, `DP0_AUX`/`DP0_AUXDET`, `USB0_DN/DP` (CCC-Tunnel?) auf S. 43 **[sch p43]**, **[sch p3]**, **[docs]**.
  Der HDMI-Ausgang ist also **kein natives DP**, sondern ueber den Converter.
- **2x USB-C DP 1.4 Alt Mode** (bis 4K120): DP-Lanes + AUX an J15/J8 **[docs]**, **[sch p36]**.
  Welche DP-Ports (`DP0`/`DP1`) an J15/J8 liegen: **[open]**.

## 8. Audio

- Codec **WCD9385** (Qualcomm) ueber **SoundWire** zum SoC, Ausgang auf Headphone-Jack **[sch p3]**, **[sch p50]**.
- Analog-Mikrofon-Leitungen AMIC1..AMIC7 ( differential) und `AUX_OUT_M/P` auf S. 50 **[sch p50]**;
  Mikrofon-Connector und 3.5-mm-Headphone-Jack **[docs]**.
- `WCD_BUCK_FLYB_GND`-Rail auf S. 50 **[sch p50]**.

## 9. Header und Sonstiges

- **40-Pin-GPIO-Header** (2.54 mm): UART / I2C / SPI / GPIO / PWM; auf dem Blatt zusätzlich
  **BL24C16F** (I2C-EEPROM, vermutlich Board-ID) und Level-Shifter `DMP2160UFDB`/`BAT54CW` **[sch p37]**, **[docs]**.
- **Luefter-Connector** 3-Pin 1.0 mm **[docs]**; PWM-Nets `PWM1_CON`/`PWM2_CON` auf S. 37 **[sch p37]**.
- WiFi/BT-Module sind steckbar (M.2 E-Key), Antennen ueber I-PEX **[sch p39]**, **[sch p49]**.

## 10. Relevanz fuer den Malum-Port

- **EDL/Flashen laeuft ueber USB-C0 (J15)**: der EDL-Button und die Boot-Straps (S. 35) gehoeren
  zusammen; fuer den Malum-Loader ist J15 der einzige sichere Recovery-Pfad **[sch p35-36]**, **[sch p3]**.
- **USB-C-Gadget-Ziel**: J15 oder J8; die CC-Policy (VBUS, Rollentausch, Orientierung) liegt auf den
  SMB2351 ueber SPMI — im Linux-Stack handled das `pmic-glink`/TCPC auf dem ADSP; fuer Malum fehlt
  dieser Pfad noch (siehe [2026-12-18-q8b-usb-ncm-design.md](../superpowers/specs/2026-12-18-q8b-usb-ncm-design.md)).
- **USB-A-SS-Ports** hängen am Multiport-Controller `usb_2`; ein Host-Treiberpfad (xHCI) existiert in
  Malum bisher nicht fuer Q8B.
- **HDMI ueber CH7218A**: ein nativer macOS-DP-Treiber sieht den Converter nicht als DP-Panel; die
  HDMI-Ausgabe ist fuer den Port erst relevant, wenn der Converter-Treiber oder DP-Alt-Mode geht.
- **Ethernet** braucht den QPS615-Bridge-Treiber (eigene Notiz); **NVMe** ueber die M.2-Slots ist
  ueber den vorhandenen PCIe-Pfad planbar ([2026-12-17-q8b-smmu-nvme.md](../superpowers/plans/2026-12-17-q8b-smmu-nvme.md)).
- **GPU**: Adreno 690 ist on-die; es gibt keine PCIe-GPU. Der GPU-Pfad bleibt der A690-Bring-up
  ([2026-12-17-q8b-a690-bringup.md](../superpowers/specs/2026-12-17-q8b-a690-bringup.md)).

## 11. Offene Punkte

1. Silkscreen-Zuordnung J15/J8 <-> USB-C0/USB-C1.
2. Controller-Mapping der USB-A-SS-Ports (`usb_2`-Multiport?) und der Hub-Rest-Nets `USB4/5_HS_*`.
3. SMB2351-Registersequenz und PD-Policy (wer im Linux-Stack was handled; was UEFI nach
   `ExitBootServices` zuruecklaesst).
4. PHY-Power/Clock-Zustand nach UEFI-UEbergabe fuer USB0/USB1/USB2-SS.
5. Lane-Mapping FPC-Connector / I-PEX / 50-Pin-B2B <-> QPS615 bzw. SoC.
6. DP-Port-Zuordnung zu J15/J8 und zum CH7218A.
7. UFS-Modul: welche Groessen/Hersteller werden supported (Steckverbinder, keine Lotesdaten im Schaltbild).

Status 2026-12-19: Punkt 3 (Mechanik), Punkt 7 und die CH7218A-Frage sind geklaert, Punkt 2 teilweise —
siehe Nachtrag §12; die Punkte 1, 4, 5, 6 und das Q8B-Port-Mapping bleiben offen.

## 12. Nachtrag 2026-12-19 (Multiagent-Recherche: Linux-DTS und Treiber-Fakten)

Quellen: upstream Linux `sc8280xp.dtsi`, `sc8280xp-crd.dts`, `sc8280xp-lenovo-thinkpad-x13s.dts`
(torvalds/master), `drivers/usb/dwc3/dwc3-qcom.c`, `drivers/mfd/qcom-spmi-pmic.c`,
`drivers/soc/qcom/pmic_glink*.c`, Chrontel-Datenblatt-Zusammenfassung + AN-B054, Radxa-Doku/Accessories.
Keine Board-Verifikation.

- **USB-Topologie (bestaetigt §4):** `usb_2` ist der Multiport-Controller (`qcom,sc8280xp-dwc3-mp`,
  `dr_mode = "host"` hart im dtsi): 4 HS-Phyes (`usb_2_hsphy0..3` @ `0x88e7000`-`0x88ea000`), 2 SS-faehige
  Uni-Phyes (`usb_2_qmpphy0/1` @ `0x88ef000`/`0x88f1000`), SID `0x800`, IRQ 133. `usb_0`/`usb_1` haben je
  2 Ports (HS + SS), die SS-Phyes sind 4-Lane-QMP-Combos (`0x88eb000`/`0x8903000`). CRD/X13s setzen
  `usb_0_dwc3`/`usb_1_dwc3` auf `dr_mode = "host"` und nutzen `pmic-glink` + PI3USB102-SBU-Mux. Das
  Q8B-Mapping (J15=usb_0, J8=usb_1, USB-A=usb_2) bleibt **[open]**: es gibt kein Q8B-dtsi upstream.
- Beobachtung (Konfidenz mittel): `dwc3-qcom.c` (master) matcht nur noch `"qcom,snps-dwc3"`, waehrend das
  dtsi `"qcom,sc8280xp-dwc3"` verwendet — mitten in einer Cleanup-Serie (patchwork 2026-03). QSCRATCH-
  Register: `HS_PHY_CTRL 0x10` (bit 20 UTMI_OTG_VBUS_VALID, bit 28 SW_SESSVLD_SEL), `SS_PHY_CTRL 0x30`
  (bit 24 LANE0_PWR_PRESENT), `DWC3_QCOM_MAX_PORTS 4`.
- **SMB2351 (Klaert §11.3-Mechanik):** Der SMB2351 ist ein Qualcomm-Battery-Charger/System-Power-Manager
  (SPMI-PMIC, 2 USID); mainline hat nur die MFD-Shell (`qcom-spmi-pmic.c`). CC/PD/Role-Switch laeuft auf
  der **ADSP-Firmware** ueber den `pmic_glink`-rpmsg-Kanal `PMIC_RTR_ADSP_APPS` (Clients: altmode, UCSI,
  Power-Supply); der ADSP-Charger-PDR-Service `msm/adsp/charger_pd` steuert den SMB2351 via SPMI.
  `qcom_pmic_typec*` betrifft PM8150B/PMI632, nicht SMB2351. Konsequenz fuer Malum: eigener SPMI-Treiber
  oder ADSP-Service; die Registersequenz nach UEFI bleibt offen.
- **CH7218A (Klaert §7/§10):** Hersteller ist **Chrontel** (nicht WCH): DP-1.4a-RX-zu-HDMI-2.1-TX-
  Protokollkonverter, 68-QFN, HDCP 1.4/2.3, DSC-1.2a-Decode, EDID-Buffer, USB-PD 3.0 auf CC, USB-Billboard.
  Host-seitig treiberlos; kein mainline-DRM-Bridge-Treiber (nur ein AMD-PCON-Whitelist-Eintrag fuer VRR).
  Firmware-Konfiguration/Update laeuft ueber **DP AUX** mit proprietärem Tooling (Chrontel-ID `2B 02 F0`,
  `ch7218_fwu` auf `/dev/drm_dp_aux*`). Voll-Datenblatt nur unter NDA.
- **UFS (loest §11.7 auf):** kein blanker UFS-BGA, sondern ein steckbares **Radxa-UFS-Modul** (Edge-
  Connector im B2B-Sockel), 64 GB-1 TB, UFS 3.1 G4 x2; Modul-NANDs laut Q6A-Doku Samsung
  KLUDG4UHDC-B0E1 (128 GB) / Kioxia THGJFGT1E45BAILB (256 GB); eine Drittliste nennt "UFS 2.1" — der
  offiziellen Doku vertrauen, Diskrepanz notiert. Q8B-Sockel-Teilenummer: nicht gefunden. Hinweis: das
  Spec-Non-Goal vom 2026-12-17 (NVMe ist Boot- und Root-Disk, kein UFS) bleibt davon unberuehrt.
- **Firmware/UEFI:** siehe [2026-12-19-q8b-firmware-uefi.md](2026-12-19-q8b-firmware-uefi.md) (EBS-Handler,
  EDL, Reservate, Boot-Pfade).