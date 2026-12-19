# Audit: PDDRMmsm-Behauptungen vs. Upstream Linux/freedreno

Herkunft: Multiagent-Audit-Lauf 2026-12-19 (read-only); Bericht unverändert übernommen. Stände und
Quellen siehe Ende. Korrekturen für den GPU-Port-Plan sind in
`docs/superpowers/plans/2026-12-19-pddrmmsm-q8b-gpu-port.md` §8 als Nachtrag vermerkt.

**Auftrag:** Read-only-Verifikation der Behauptungen aus `docs/superpowers/plans/2026-12-19-pddrmmsm-q8b-gpu-port.md` gegen Upstream-Referenzen. Keine Repo-Änderungen.

**Stände:**
- **PDDRMmsm:** `github.com/PureDarwin/PureDarwin`, `src/Kernel/Extensions/PDDRMmsm/`, Commit `6c726b7b339d3bf6b71544f23198d8774e521647` (geprüft via raw.githubusercontent.com).
- **Linux:** `torvalds/linux`, aktueller Master (geprüft via git.kernel.org cgit `plain/`).

**Zwei Korrekturen zum Plan/Stand der Recherche:**
1. **Linux-Baum reorganisiert:** `a6xx_rm.c` existiert nicht mehr — der Inhalt wurde in `drivers/gpu/drm/msm/adreno/a6xx_gpu.c` überführt. Verweise auf „a6xx_rm.c" im Plan sind veraltet, die Inhalte sind aber alle in a6xx_gpu.c/a6xx_gmu.c/a6xx.h nachweisbar.
2. **SMMU-500 ≠ arm-smmu-v3:** Der GPU-SMMU auf SC8280XP (`qcom,sc8280xp-smmu-500`, arm-smmu-qcom.c:752) wird von `drivers/iommu/arm/arm-smmu/arm-smmu.c` + `arm-smmu-qcom.c` behandelt (Adreno-Impl `qcom_adreno_smmu_500_impl`, arm-smmu-qcom.c:655). `arm-smmu-v3.c` ist für SMMUv3-Hardware und für diesen Fall **nicht** relevant. PDDRMmsms eigener SMMU-500-Treiber ist damit architektonisch korrekt einsortiert.

**Register-Adressierung:** Upstream-XML-Offsets sind in Words; `gpu_write` multipliziert mit 4 (msm_gpu.h:644). PDDRMmsm `gpu_write` macht similarly `word * 4`. Konventionen konsistent — keine Diskrepanz.

---

## Task 1: GMU-/CP-/Sentinel-SSR-Gate-/CP-Halt-Sequenz

Verglichen: PDDRMmsm `a6xx_gmu_start`, `gmu_rscc_init`, `hfi_table_init`, `a6xx_hw_init`, `a6xx_cp_start` gegen Upstream `a6xx_gmu_fw_start`, `a6xx_gmu_rpmh_init`, `a6xx_hfi_init`/`a6xx_hfi_queue_init`, `hw_init`/`a6xx_set_cp_protect`, `bus_halt`.

| # | Behauptung (PDDRMmsm/Bringup-Spec) | Upstream-Referenz | Urteil |
|---|---|---|---|
| 1.1 | `a6xx_gmu_start`-Registersequenz: CM3_BOOT_CONFIG=2, AHB_FENCE_RANGE_0=0x802800a0, CM3_CFG=0x4052, HFI_SFR_ADDR=0x06090000, SYS_BUS/ICACHE/DCACHE_CONFIG=1, PWR_COL_INTER_FRAME_CTRL=0x9c40400, GBIF_QSB_SIDE0-3=0x00071620 | `a6xx_gmu_fw_start` (a6xx_gmu.c:946) — alle Werte identisch; HFI_SFR_ADDR = computed chipid 0x06090000 für A690; GBIF_QSB = a640_gbif-Wert, den a690 laut Katalog nutzt (a6xx_catalog.c:1186 `gbif_cx = a640_gbif`) | **bestätigt** (value-for-value) |
| 1.2 | OOB-Bits 30/31 (set_new/ack_new) statt „XML 18/26" | `a6xx_gmu_oob_bits` (a6xx_gmu.c:375): non-legacy 30/31, legacy 16/24. Die XML-Bits 18/26 (a6xx_gmu.xml, A6XX_GMU_OOB-Bitset) sind stale — Upstream-Code nutzt sie ebenfalls nicht | **bestätigt** (PDDRMmsm folgt dem Code, nicht der XML; XML ist der Fehler) |
| 1.3 | OOB GPU_SET wird während des Boots gesetzt (nach HFI-Start, vor GX-Regs) | `hw_init` setzt `GMU_OOB_GPU_SET` bei Eintritt (a6xx_gpu.c:1190), aber nur bei `!adreno_has_gmu_wrapper`; a690 hat `gmu_is_wrapper=false` (Katalogeintrag setzt es nicht) → Pfad greift. Clear am Ende von hw_init (a6xx_gpu.c:1533) | **bestätigt** (Placement-Delta: Upstream am hw_init-Anfang, PDDRMmsm nach HFI-Start — funktional gleichwertig) |
| 1.4 | HFI-Msg-IDs (4,3,14,10,30) + HFI-Tabellen-Init (120 Bytes, qhdr_offset 6, qhdr_size 12, 2 Queues, Typ 0xa00+q, Größe 1024, Watermarks 1) | `a6xx_hfi_init`/`a6xx_hfi_queue_init` (a6xx_hfi.c); IDs in a6xx_hfi.h: PERF_TABLE=4, BW_TABLE=3, CORE_FW_START=14, START=10, GX_BW_PERF_VOTE=30 | **bestätigt** |
| 1.5 | `gmu_rscc_init`: seq-uCode 0xeaaae5a0/0xe1a1ebab/0xa2e0a581/0xecac82e2/0x0020edad, PDC_SEQ_START_ADDR=0x4520, MATCH 0x4510/0x4514, GPU_ENABLE_PDC=0x80000001, GPU_SEQ_START_ADDR=0 | `a6xx_gmu_rpmh_init` (a6xx_gmu.c:687) — exakt identisch | **bestätigt**; Delta: PDDRMmsm lässt PDC-Sequencer-uCode + TCS1/TCS3 (Sleep/Wake) weg — konsistent mit fehlendem Sleep-Pfad |
| 1.6 | `hw_init`: CP_PROTECT_CNTL=0xb (Bits 0,1,3), sProtect[32] + sProtectExtra {0x870:0xaffcf000, 0x871:0x7ffcfc00, 0x87f:0x80011c00}, PC_DBG_ECO_CNTL=0x00800200, CP_CHICKEN_DBG=0x00028801, Bikubic-Gewichte | `hw_init`/`a6xx_set_cp_protect` (a6xx_gpu.c:723); `a690_protect_regs` (a6xx_catalog.c:633-670); Protect-Makros NORDWR=(1<<31)\|(len<<18)\|reg (a6xx_gpu.h:245/254); prim_fifo_threshold=0x00800200 (a6xx_catalog.c:1188) | **bestätigt** — sProtect[32] dekodiert exakt auf die ersten 32 Einträge von a690_protect_regs; sProtectExtra = Einträge 33-35 inkl. CP_PROTECT(47)-Last-Span-Trick |
| 1.7 | CP-Halt: GBIF_HALT-Sequenz (Spec 9.4): GBIF_CLIENT_HALT_MASK=BIT(0), GBIF_ARB_HALT_MASK=BIT(1) | `bus_halt` (a6xx_gpu.c:2083-2119) — identische Maske(n) und Reihenfolge | **bestätigt** |

**Task 1 gesamt: bestätigt.** Die Sequenz ist weitgehend deckungsgleich mit Upstream. Deltas (alle dokumentiert, kein Korrektheitsproblem): OOB-XML-Bits veraltet; PDC-Sequencer-uCode/Sleep-Wake-TCS weggelassen; OOB-Placement leicht verschieden; kein RPMh-Start/ICC-Votes (siehe Task 4).

---

## Task 2: SMMU-500 — Non-Cacheable-TCR-Walks

Verglichen: PDDRMmsm `smmu_bank_gpu`/`smmu_bank_gmu` (pd_msm_smmu500.c:318/350) gegen `arm-smmu.c`, `arm-smmu-qcom.c`, `io-pgtable-arm.c`, `sc8280xp.dtsi`.

| # | Behauptung (PDDRMmsm) | Upstream-Referenz | Urteil |
|---|---|---|---|
| 2.1 | `CB_TCR=0x80100010` (SH0=NS, ORGN0/IRGN0=NC, T0SZ=16, EAE); Kommentar: Linux' `0xb5103510` (kB510=WBWA/IS, kcoherente Walks) verursachte GPU-Faults (FSR 0x80000402, V1) durch stale Cache-Zeilen beim kohärenten Walk | `io_pgtable_arm.c:1011-1026`: bei `coherent_walk` → SH=IS, IRGN/ORGN=WBWA; sonst → SH=OS, IRGN/ORGN=NC. `arm_smmu.c:811` setzt `.coherent_walk` aus `ARM_SMMU_FEAT_COHERENT_WALK`, das aus `of_dma_is_coherent()` folgt (arm_smmu.c:2062-2063). **`sc8280xp.dtsi`: `gpu_smmu`-Node (`iommu@3da0000`, Zeile 3531) hat `dma-coherent` (Zeile 3568)** → Upstream nutzt auf SC8280XP kohärente, cachebare WBWA/IS-Walks | **Abweichung** — bewusst, hardware-beobachtet. Beide Varianten architektonisch legal. Wichtig: Nicht „Upstream verlangt NC-Walks" — Upstream macht auf diesem SoC das **Gegenteil** (kohärente Walks). PDDRMmsms NC-Walk ist eine dokumentierte Deviation wegen beobachteter Faults |
| 2.2 | ACTLR=0x303 | `arm_smmu_qcom.c:37-43`: qcom,adreno ACTLR = `PREFETCH_DEEP\|CPRE\|CMTLB` = 0x303 (PREFETCH_SHIFT=8, CPRE=BIT(1), CMTLB=BIT(0)) | **bestätigt** (exakt) |
| 2.3 | Buffer non-cacheable gemappt (MAIR0=0xf404ff44, AttrIndx 0 = 0x44) | konsistent mit NC-Walk-Entscheidung (internal consistency) | **bestätigt** (innere Konsistenz) |
| 2.4 | (Korrektur) SMMU-500 wird von arm-smmu.c/arm-smmu-qcom.c behandelt, **nicht** arm-smmu-v3.c | `qcom,sc8280xp-smmu-500` → `qcom_smmu_500_impl0_data` → `qcom_adreno_smmu_500_impl` (arm_smmu_qcom.c:752, 655). arm-smmu-v3.c = SMMUv3-Hardware, hier irrelevant | **Korrektur** (Plan/Referenz auf arm-smmu-v3 ist irreführend) |

**Task 2 gesamt: Abweichung (bewusst).** PDDRMmsms Non-Cacheable-Walks weichen von Upstreams kohärentem WBWA/IS-Walk ab (begründet via `dma-coherent` in sc8280xp.dtsi + beobachtete FSR 0x80000402-Faults). ACTLR=0x303 ist exakt Upstream-konform. Der Plan sollte klarstellen: NC-Walks sind eine PDDRMmsm-spezifische, hardware-begründete Deviation — kein Upstream-Erfordernis.

---

## Task 3: a6xx_zap / RBBM_SECVID_TRUST_CNTL

Verglichen: PDDRMmsm `a6xx_zap` (pd_msm_a6xx.c:401), `a6xx_start` (822/877) gegen `a6xx_zap_shader_init`, Zap-Fallback und `adreno_zap_shader_load`.

| # | Behauptung (PDDRMmsm/Plan) | Upstream-Referenz | Urteil |
|---|---|---|---|
| 3.1 | `a6xx_zap` gibt -ENODEV zurück, wenn `st->zap_phys==0`; `a6xx_start` schlägt hart fehl | `adreno_zap_shader_load` (adreno_gpu.c:176) gibt -ENODEV zurück, wenn kein verfügbares „zap-shader"-DT-Child existiert | **bestätigt** (für PDDRMmsm-Verhalten) |
| 3.2 | Kein RBBM_SECVID_TRUST_CNTL-Write in PDDRMmsm (nur SECVID_TSB_CNTL=0xf803, TSB_TRUSTED_BASE=0xf800, TSB_TRUSTED_SIZE=0xf802 — alle XML-konform) | **Upstream HAT den Fallback:** a6xx_gpu.c:1499-1520 — wenn `a6xx_zap_shader_init` -ENODEV liefert → `dev_warn_once("Zap shader not enabled - using SECVID_TRUST_CNTL instead")` + `gpu_write(REG_A6XX_RBBM_SECVID_TRUST_CNTL, 0x0)`. RBBM_SECVID_TRUST_CNTL = Word 0xF400 (a6xx.xml:775) | **Abweichung/Nuance:** Der vom Plan vorgeschlagene „gated Fallback" ist **Standard-Upstream-Verhalten** (normaler No-Zap-Pfad), nicht experimentell. PDDRMmsms hartes Scheitern ist die eigentliche Abweichung |
| 3.3 | Zap-SCM-Pfad manuell (SCM 0x42000201/02/05, PAS_ID_GPU=13) | Upstream: `qcom_mdt_load` + `qcom_pas_auth_and_reset` (adreno_gpu.c:141-156); PDDRMmsm macht dasselbe manuell | **bestätigt** |

**Task 3 gesamt: bestätigt für PDDRMmsm, mit wichtiger Nuance.** Upstream besitzt den SECVID_TRUST_CNTL-Zap-less-Fallback bereits als Standardverhalten (a6xx_gpu.c:1507-1517). Der Plan rahmt ihn als experimentell/sicherheitskritisch ein; Upstream behandelt ihn als den normalen No-Zap-Pfad. PDDRMmsms hartes Scheitern ohne Fallback ist die tatsächliche Abweichung vom Upstream-Verhalten.

---

## Task 4: Weitere A6xx-Fakten (Bestätigungen / Abweichungen / Unbekanntes)

| # | Fakt (PDDRMmsm) | Upstream-Referenz | Urteil |
|---|---|---|---|
| 4.1 | SQE: „GPU bekommt Datei ab Byte 4" (Spec 4.2) | `adreno_fw_create_bo` (adreno_gpu.c:652-658): `memcpy(ptr, &fw->data[4], fw->size - 4)` — Upstream überspringt die ersten 4 Bytes. `a6xx_ucode_check_version` (a6xx_gpu.c:1041) gibt für a660_sqe.fw ohne Versionsprüfung `true` zurück | **bestätigt** (Upstream macht denselben 4-Byte-Skip) |
| 4.2 | Chip-Identität | `adreno_gpu->chip_id = config->chip_id` (adreno_gpu.c:1209), config = platform_data; Katalog matcht über `.chip_ids = ADRENO_CHIP_IDS(0x06090000)` (a6xx_catalog.c:1171). Identität stammt aus DT/Platform-Matching, **nicht** aus Chip-ID-Register-Read | **bestätigt** (stützt Plan-P0-Task-3-These) |
| 4.3 | GBIF_SCACHE_CNTL0=0x3100 / CNTL1=0xc6318c hardcoded am Ende von gmu_start | Upstream berechnet SCID aus LLC-Slices (`a6xx_llc_activate`, a6xx_gpu.c:1969) — Placement und Werte verschieden | **Abweichung** (Plan flaggt Placement bereits) |
| 4.4 | Kein RPMh-Start / keine Interconnect-Votes | Upstream `a6xx_rpmh_start` + icc; Bringup-Spec notiert, dass CPU die RPMh-BW-Votes macht | **Abweichung/unbekannt** (PDDRMmsm verlässt sich auf CPU-/Firmware-Votes; für Bare-Metal-Brief ungeprüft, ob ausreichend) |
| 4.5 | Hardcodierte Firmware inkl. X13s-spezifischem Zap-Pfad `qcom/sc8280xp/LENOVO/21BX/qcdxkmsuc8280.mbn` | Upstream: DT-`firmware-name` oder `info->zapfw` = "a690_zap.mdt" (a6xx_catalog.c:1182); `adreno_zap_shader_load` liest `firmware-name` aus DT (adreno_gpu.c:82) | **Abweichung** (X13s-spezifische Hardcodierung; für Q8B-Port relevant) |
| 4.6 | RBBM_INT_0_MASK=0 (Polling; realer Wert 0x03d0e242 auskommentiert) | Upstream nutzt A6XX_INT_MASK (Interrupts) | **Abweichung** (Polling vs. Interrupts — für Briefing-Bringup vertretbar) |
| 4.7 | GMU-Speicher: sGmuRanges hardcodiert {0x4000+0x441000, 0x445000+0x1000, 0x446000+0x8000, 0x44e000+0xbb2000, 0x60000000+0x4000, 0x60004000+0x8000, 0x60400000+0x7000} | Upstream deckt dieselben Regionen ab (icache 0x4000..0x1000000, dummy 0x60000000, debug 0x60400000), allokiert log/HFI aber dynamisch in 0x60001000..0x80000000. PDDRMmsm: HFI bei 0x60008000, Q0=0x60009000, Q1=0x6000a000 — entspricht Upstream-Layout (Tabelle+Queues bei +0x1000/+0x2000) | **bestätigt** (Layout) / **Abweichung** (hardcodiert vs. dynamisch) |
| 4.8 | PWR_COL_CP_MSG hardcodiert 0x60004003 | Upstream berechnet aus log-BO | **Abweichung** |
| 4.9 | Kein Stop-/Reset-/SSR-/Recovery-Pfad | (Plan-Finding #3, kodenseitig konsistent) | **bestätigt** (Abwesenheit bestätigt — kein SSR-Gate im Upstream-Sinn vorhanden) |

**Task 4 gesamt: gemischt.** Bestätigt: SQE-4-Byte-Skip, Chip-Identität aus DT, GMU-Layout, fehlender Recovery-Pfad. Abweichungen: hardcodierte Werte (GBIF_SCACHE, Firmware-Pfade, PWR_COL_CP_MSG), kein RPMh/ICC, Polling statt Interrupts.

---

## Gesamtfazit

| Task | Urteil |
|---|---|
| 1 — GMU/CP/Sentinel/CP-Halt-Sequenz | **bestätigt** (value-for-value; nur dokumentierte Deltas) |
| 2 — SMMU-500 NC-TCR-Walks | **Abweichung** (bewusst, hardware-beobachtet; Upstream nutzt auf SC8280XP kohärente WBWA/IS-Walks via `dma-coherent`). ACTLR bestätigt. **Korrektur:** SMMU-500 = arm-smmu.c/arm-smmu-qcom.c, nicht arm-smmu-v3.c |
| 3 — zap/SECVID_TRUST_CNTL | **bestätigt für PDDRMmsm, mit Nuance:** Upstream hat den SECVID_TRUST_CNTL-No-Zap-Fallback bereits als Standard (a6xx_gpu.c:1507-1517); PDDRMmsms hartes Scheitern ist die Abweichung |
| 4 — weitere Fakten | **gemischt** (SQE-Skip + DT-Identität bestätigt; diverse Hardcodierungen/fehlendes RPMh = Abweichungen) |

**Zentrale Korrekturen für den Plan:**
1. `a6xx_rm.c` → `a6xx_gpu.c` (Linux-Baum reorganisiert).
2. SMMU-500 wird von `arm-smmu.c`+`arm-smmu-qcom.c` behandelt, **nicht** `arm-smmu-v3.c`.
3. Der SECVID_TRUST_CNTL-Fallback ist **kein** experimenteller PDDRMmsm-Trick, sondern Upstream-Standardverhalten für zap-less-Betrieb.
4. PDDRMmsms Non-Cacheable-SMMU-Walks weichen **vom Upstream-Verhalten ab** (Upstream = kohärente Walks dank `dma-coherent`); die Begründung (FSR 0x80000402 durch stale Cache-Zeilen) ist hardware-beobachtet und muss als solche dokumentiert bleiben.

---

## Quellenliste

**PDDRMmsm** — `github.com/PureDarwin/PureDarwin`, Commit `6c726b7b339d3bf6b71544f23198d8774e521647`, Pfad `src/Kernel/Extensions/PDDRMmsm/`:
- `pd_msm_a6xx_gmu.c` — a6xx_gmu_start:385, OOB-Defines:453-455, a6xx_gmu_oob_gpu:458, gmu_rscc_init:265, hfi_table_init:297, sGmuRanges:148, a6xx_gmu_load:202
- `pd_msm_a6xx.c` — sProtect:105, sProtectExtra:111, a6xx_hw_init:216, a6xx_cp_start:304, a6xx_zap:401, a6xx_start:822
- `pd_msm_smmu500.c` — smmu_bank_gpu:318 (TCR-Kommentar:332-338), smmu_bank_gmu:350
- `pd_msm_a6xx_regs.h`, `pd_msm_gpucc8280.c`, `a690-sc8280xp-bringup.md` (X13s-Beobachtungsspec)

**Linux** — `torvalds/linux`, Master (`drivers/gpu/drm/msm/adreno/`, `drivers/iommu/arm/arm-smmu/`):
- `a6xx_gmu.c` — a6xx_gmu_oob_bits:375, a6xx_gmu_set_oob:412, a6xx_gmu_rpmh_init:687, a6xx_gmu_fw_start:946, a6xx_gmu_shutdown:1441
- `a6xx_gpu.c` — hw_init:1179, OOB-Set:1190, OOB-Clear:1533, Zap-Fallback:1499-1520, a6xx_set_cp_protect:723, a6xx_ucode_check_version:985/1041, bus_halt:2083, a6xx_llc_activate:1969
- `a6xx_gpu.h` — A6XX_PROTECT-Makros:245/254
- `a6xx_catalog.c` — a690-Eintrag:1171 (chip 0x06090000, a660_sqe.fw/a660_gmu.bin, zapfw a690_zap.mdt, gbif_cx=a640_gbif, gmu_cgc_mode=0x00020200, prim_fifo_threshold=0x00800200), a690_protect_regs:633, a640_gbif:672
- `a6xx_hfi.c`/`a6xx_hfi.h` — Msg-IDs (PERF_TABLE=4, BW_TABLE=3, CORE_FW_START=14, START=10, GX_BW_PERF_VOTE=30)
- `adreno_gpu.c` — adreno_zap_shader_load:176, adreno_fw_create_bo:646 (4-Byte-Skip:652-658), chip_id:1209, firmware-name aus DT:82
- `adreno_gpu.h` — adreno_has_gmu_wrapper:300
- `msm_gpu.h` — gpu_write:644
- `a6xx.xml` — SECVID_TRUST_CNTL 0xF400:775; `a6xx_gmu.xml` — OOB-Bitset:15-27 (GPU_SET=18, CHECK/CLEAR=26 — stale vs. Code)
- `arm-smmu.c` — coherent_walk:811, of_dma_is_coherent:2062-2063
- `arm-smmu-qcom.c` — ACTLR PREFETCH_DEEP|CPRE|CMTLB:35-43, qcom_adreno_smmu_500_impl:655, qcom,sc8280xp-smmu-500:752
- `io-pgtable-arm.c` — TCR-Aufbau:1011-1026
- `arch/arm64/boot/dts/qcom/sc8280xp.dtsi` — gpu:3393, iommus:3403, gpu_smmu (iommu@3da0000):3531, dma-coherent:3568

**URLs:**
- PDDRMmsm: `https://github.com/PureDarwin/PureDarwin` (raw.githubusercontent.com bei Commit 6c726b7)
- Linux: `https://git.kernel.org/pub/scm/linux/kernel/git/torvalds/linux.git` (cgit `plain/`-URLs)