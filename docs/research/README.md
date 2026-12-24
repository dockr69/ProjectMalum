# Research notes

Datierte Momentaufnahmen der Recherche, keine aktive Anleitung. Aktive Spezifikationen, Pläne und ADRs bleiben unter `docs/superpowers/` bzw. in den jeweiligen Modul-Dokumenten.

## Aufbau

- **Dateiname:** `YYYY-MM-DD-thema.md`, kleingeschrieben mit Bindestrichen, z. B. `2026-12-19-macos-arm64-ecosystem.md`. Das Datum ist das Recherchedatum.
- **Granularität:** ein Dokument pro Rechercheauftrag/Thema; keine `part2`-Dateien oder unnötigen Unterordner.
- **Kopf:** Titel, Datum, Ziel/Frage, Methode und bei Bedarf Branch/Commit. Danach thematische Abschnitte mit Quellen, Befunden und offenen Fragen.
- **Evidenz:** Hosttests, Emulator und reale Hardware sowie bloße Projektangaben getrennt kennzeichnen; keine ungeprüften Hardware- oder Erfolgsclaims.
- **Herkunft/Lizenz:** bei fremdem Code oder Daten Quelle, Commit/Version und Lizenz nennen; keine proprietären Artefakte kopieren.
- **Historie:** alte Befunde nicht still überschreiben. Korrekturen als datierten Nachtrag im Dokument oder als neue datierte Notiz festhalten.
- **Neue Notiz:** Datei anlegen, Tabellenzeile chronologisch einfügen und Verweise aus Specs/Plänen auf den neuen Pfad aktualisieren.

## Index (älteste zuerst)

| Datum | Dokument | Thema |
|---|---|---|
| 2026-10-30 | [2026-10-30-pi5-emulation-research.md](2026-10-30-pi5-emulation-research.md) | Pi-5-QEMU-Emulation und Firmware |
| 2026-12-16 | [2026-12-16-q8b-adreno-research.md](2026-12-16-q8b-adreno-research.md) | Q8B / Adreno 690 Web-Recherche |
| 2026-12-18 | [2026-12-18-q8b-tc956x-ethernet.md](2026-12-18-q8b-tc956x-ethernet.md) | Q8B Ethernet TC956x/QPS615 |
| 2026-12-19 | [2026-12-19-macos-arm64-ecosystem.md](2026-12-19-macos-arm64-ecosystem.md) | Konsolidierte Ökosystem-Recherche (Pectin, PureDarwin, UniXNU, Snapintosh, HakiOS) |
| 2026-12-19 | [2026-12-19-q8b-hardware-inventory.md](2026-12-19-q8b-hardware-inventory.md) | Q8B-Hardware-Inventar aus Schaltbild v1.30 (Ports, Power, PCIe, Audio) |
| 2026-12-19 | [2026-12-19-q8b-stock-macos-driver-contracts.md](2026-12-19-q8b-stock-macos-driver-contracts.md) | Stock-macOS-Treibervertraege (PCIe-RC, NVMe, Ethernet, Display) |
| 2026-12-19 | [2026-12-19-q8b-firmware-uefi.md](2026-12-19-q8b-firmware-uefi.md) | Q8B-Firmware/UEFI: Boot-Kette, EBS-Zustand, EDL |
| 2026-12-19 | [2026-12-19-pddrmmsm-a690-audit.md](2026-12-19-pddrmmsm-a690-audit.md) | PDDRMmsm/A690-Audit gegen Upstream Linux/freedreno |
| 2026-12-19 | [2026-12-19-metal-air-toolchain.md](2026-12-19-metal-air-toolchain.md) | AIR-Toolchain/Versionierung: Stock-27-AIR 2.9, malum-air2v3d-Coverage, A6xx-Lücken |
| 2026-12-19 | [2026-12-19-nir-a6xx-backend.md](2026-12-19-nir-a6xx-backend.md) | NIR→A6xx-Backend: Mesa ir3 (Turnip FD690) als wiederverwendbarer Compiler; nak existiert nicht in Mesa |
| 2026-12-19 | [2026-12-19-metal-plugin-contract.md](2026-12-19-metal-plugin-contract.md) | Stock-Metal-Plug-in-Vertrag: IOGPU/IOAccelerator-Discovery, Feature-Gating, AIRNT*-Compiler-Pfad, Headless-Meilensteine |
| 2026-12-19 | [2026-12-19-q8b-mdss-dp-smb2351-deep-dive.md](2026-12-19-q8b-mdss-dp-smb2351-deep-dive.md) | MDSS/DP-Controller (SC8280XP: 4×DP, dp0/dp1 teilen Combo-PHY mit USB-SS) + SMB2351/USB-C-PD-Vertiefung |
| 2026-12-19 | [2026-12-19-windowserver-minimal-shader-set.md](2026-12-19-windowserver-minimal-shader-set.md) | Minimal-Shader-Set für bootenden Desktop (Tier 0/1/2), AIR-Intrinsic-Lücken in air_to_nir, 33/33-Claim-Diskrepanz |
| 2026-12-19 | [2026-12-19-q8b-pcie-rc-stock-iosource-findings.md](2026-12-19-q8b-pcie-rc-stock-iosource-findings.md) | PCIe-RC für Stock-IOPCIFamily: DWC-Bring-up, IOPCIFamily-Vertrag, iMSI-RX statt GIC-ITS, minimaler NVMe-Pfad; korrigiert „IOPCIFamily closed source" |
| 2026-12-19 | [2026-12-19-gpu-hang-recovery-research.md](2026-12-19-gpu-hang-recovery-research.md) | Adreno-6xx-Hang-Recovery/Reset: Upstream-msm, Turnip-Vertrag, Q8B-Failure-Präzedenz; Implikationen für P2/P3 |
| 2026-12-19 | [2026-12-19-asahi-transfer.md](2026-12-19-asahi-transfer.md) | Asahi Linux als Referenz (Spiegelrichtung): ADT/IOMFB/DART/SMC-Verträge, m1n1-Proxy-Tracing, Coherency, Lizenz-Grenzen |
| 2026-12-19 | [2026-12-19-air2v3d-skylight-verification-run.md](2026-12-19-air2v3d-skylight-verification-run.md) | Verifikationslauf 33/33 SkyLight→V3D `[host]`: Claim reproduzierbar, `sample_texture_1d_array` per FC-Dead-Code-Elimination entschärft; Caveats (minimale Ausgabe, „0 Spills" ungeprüft); macOS-Build-Workarounds |
| 2026-12-19 | [2026-12-19-air2v3d-skylight-verification-run.md](2026-12-19-air2v3d-skylight-verification-run.md) | Verifikationslauf 33/33 SkyLight→V3D `[host]`: Claim reproduzierbar, `sample_texture_1d_array` per FC-Dead-Code-Elimination entschärft; Caveats (minimale Ausgabe, „0 Spills" ungeprüft); macOS-Build-Workarounds |
| 2026-12-24 | [2026-12-24-ampere-geerling-takeover.md](2026-12-24-ampere-geerling-takeover.md) | Jeff Geerlings Ampere-Port und Upstream v0.3.2: was der Q8B übernehmen kann |
| 2026-12-24 | [2026-12-24-q8b-wifi-native-plan.md](2026-12-24-q8b-wifi-native-plan.md) | Q8B Wi-Fi in the macOS menu: what the Pi driver gives us, and the steps over the MT7925 |
