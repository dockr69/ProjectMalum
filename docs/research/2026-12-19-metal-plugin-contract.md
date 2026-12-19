# Recherchebericht: Stock-MacOS Metal/WindowServer GPU-Treiber-Entdeckung & -Bindung für eine Nicht-Apple-GPU (Adreno 690, Radxa Dragon Q8B) — Malum „Route A"

Herkunft: Multiagent-Recherche-Lauf 2026-12-19 (read-only Agent); Bericht inhaltlich übernommen,
sprachliche Artefakte korrigiert. Datum: 2026-12-19. Methode: read-only. Geprüft wurden (a) die vier
genannten Malum-Dokumente, (b) `malum-metal/` und `malum-kext/`, (c) **Live-Inspektion dieses Hosts**
(macOS 27.2, Build 26B118, arm64, Apple M4 Max — gleiche 27.x-Reihe wie Malums `vma2`-Ziel) inkl.
dyld-Shared-Cache-Strings, `ioreg`, Kext-`Info.plist`s und einem selbst gebauten, headless laufenden
Metal-Probe, (d) ein Live-Compute-Probe auf dem Host.

**Evidenz-Tags:** `[host]` = Live-Inspektion auf diesem macOS-Host; `[oss]` = Open-Source-Code/Doku;
`[forum]` = Forum/Blog/Log; `[open]` = offen. Zusätzlich: `[repo]` = Malum-eigene Code-/Doku-Aussagen
(**Projektangaben**, hier *nicht* unabhängig verifiziert — insbesondere keine Q8B- oder Pi-5-Hardware-
Evidenz durch mich). **Es gibt keinerlei Q8B-Hardware-Evidenz in diesem Bericht.** Alle Host-Aussagen
bezahlen sich auf eine Apple-GPU (M4 Max) und belegen das Verhalten von Stock-`Metal.framework`/IOGPU-
Stack auf 27.x, nicht das Verhalten auf Q8B.

---

## 0. Ausgangslage im Repo (Kurzfassung, ohne Duplikation)

Der Pi-5-Porting-Guide (§ Milestone 11/12) und `ARM64E-PI5-TRANSLATION-ARCHITECTURE.md` §18.10
dokumentieren bereits: `RavynV3DAccelerator : IOGPU` publiziert `MetalPluginName`/`MetalPluginClassName`/
`IOAcceleratorTypes`, das `RavynV3DMetal.bundle` subclassed `_MTLDevice` direkt (nicht
`IOGPUMetalDevice`), und die `_MTLDevice`-Tier-1-Regeln (`featureProfile=10001`,
`argumentBuffersSupport=1`, `readWriteTextureSupport=1`, `supportsFamily:` Apple1..4/Mac1..2/Common1..3;
Tier-2 → `_limits.maxIndirectBuffers > 0`-SIGABRT) `[repo]`. Der `pddrmmsm`-Plan (P4) nennt als Ziel
`MetalPluginName`/`MetalPluginClassName`/`IOAcceleratorTypes` + Metal-Plug-in-Bundle + AIR→NIR→IR3.
**Neu in diesem Bericht:** die Host-Verifikation dieses Vertrags gegen Stock-27.2, die Entdeckung der
*zwei* Integrationsmodi (`IOGPUMetalDevice`-Subclass vs. `_MTLDevice`-Subclass), die IOGPU-SPI-Strukturen,
den Compiler-Plug-in-Pfad (`AIRNT*`/`MTLCompiler`), den korrekten headless-Device-Zugriff
(`MTLCopyAllDevices` statt `MTLCreateSystemDefaultDevice`) sowie die Host-Werte des Feature-Gatings.

---

## 1. Plug-in-Vertrag: Matching/Entdeckung und Feature-Gating

### 1.1 Entdeckungskette in Stock-27.x (host-verifiziert)

Die Kette auf dem Host (M4 Max, 27.2/26B118), jede Stufe mit Beleg:

1. **Kernel-Seite:** Der GPU-Treiber meldet einen IOKit-Dienst, der als `IOGPU`-Instanz (moderner Pfad,
   `IOGPUFamily.kext` 162.16.1) bzw. legacy als `IOAccelerator` (27.x hat beides: `IOGPUFamily.kext`
   **und** `IOAcceleratorFamily2.kext` 491) vorliegt, mit `IOMatchCategory = "IOAccelerator"` `[host]`.
   Das Host-Beispiel `AGXAcceleratorG16X` (ioreg): `IOClass=AGXAcceleratorG16X`,
   `IOProviderClass=AppleARMIODevice`, `IONameMatch=("gpu,t8015",…,"gpu,t6041")`, `IOProbeScore=10000`,
   `IOMatchCategory=IOAccelerator`, `CommandSubmissionEnabled=Yes`, `vendor-id=0x106b`, dazu
   `MetalPluginName="AGXMetalG16X"`, `MetalPluginClassName="AGXG16CDevice"`,
   `IOGLBundleName="AppleMetalOpenGLRenderer"`, `IOGLESBundleName="AppleMetalGLRenderer"`,
   `GPURawCounterBundleName`, `AGXParameterBufferMaxSize…` `[host]`.
2. **Platform-Device-Präzedenzfall (entscheidend für Q8B):** `AppleParavirtGPUIOGPUFamily.kext` (15.0.0)
   ist exakt Malums Fall — eine **Paravirt-GPU als Platform-Device ohne PCIe**: Personality
   `AppleParavirtGPUARM` mit `IOClass=AppleParavirtGPU`, `IOMatchCategory=IOAccelerator`,
   `IONameMatch="paravirtualizedgraphics,gpu"`, `IOProviderClass=AppleARMIODevice`,
   `MetalPluginClassName="AppleParavirtDevice"`, `MetalPluginName="AppleParavirtGPUMetalIOGPUFamily"`;
   verlinkt gegen `IOGPUFamily 2.0.0`, `IOMobileGraphicsFamily`, `AppleParavirtIOSurface`, `IOAVFamily`
   `[host]`. **Stock-Metal bindet also Platform-/Non-PCIe-Geräte über dieselbe IOGPU/IOAccelerator-
   Matching-Route wie PCIe-GPUs** — es gibt keinen PCIe-Sonderpfad in der Entdeckung;
   `IOProviderClass`/`IONameMatch` sind vom Treiber frei wählbar (bei Malum: Registrierung unter
   `IOResources` wie im Pi-5-Code, `malum_v3d_service.cpp:362-365` `[repo]`).
3. **Userspace-Enumeration:** `IOGPU.framework` (PrivateFramework, Userspace-KPI) offenbart die KPI-Klassen
   `IOGPUDevice`, `IOGPUCommandQueue`, `IOGPUIOCommandQueue`, `IOGPUNotificationQueue`, `IOGPUResource`,
   `IOGPUGLDrawable`, `IOGPUDeviceShmem(+Pool)` sowie legacy `IOAccelDevice/CommandQueue/Context/Resource/
   Shared/DisplayPipe/GLDrawable`; Fehlerstring „Failed to create an IOGPUDevice... IOServiceOpen returned
   kIOReturn(0x%X)" `[host]`. Der `registryID` der Metal-Device stimmt mit der ioreg-Entry-ID überein
   (Probe: `0x1000005db` == ioreg `AGXAcceleratorG16X id 0x1000005db`) — Metal-Device und Kernel-Dienst
   sind 1:1 verdrahtet `[host]`.
4. **Plug-in-Bundle-Auflösung + Vertrauensprüfung:** In der Userspace-Cache auffindbar:
   `MetalPluginName`, `MetalPluginClassName`, `deviceNameMatch` (Config-Key aus `com.apple.Metal.plist`),
   und der Trust-Pfad `[host]`:
   ```
   %s failed for team-id=%s, signing-id=%s: #%d (%s)
   KernelExtensionManagement
   /Library/GPUBundles   /System/Library/Extensions   /AppleInternal/Library/Extensions
   %s/%s.bundle
   ```
   d. h. das Bundle wird als `<Suchpfad>/<MetalPluginName>.bundle` in **drei** Verzeichnissen gesucht und
   über die Rootless-Storage-Class **`KernelExtensionManagement`** (team-id/signing-id-Prüfung)
   vertrauensgeprüft. Das deckt sich mit der Pi-5-Doku (`_gpu_bundle_find_trusted` →
   `_rootless_check_trusted_class("KernelExtensionManagement")`, Installation nach `/Library/GPUBundles` +
   `/System/Library/Extensions`) `[repo]` und erklärt, warum Malum beides Verzeichnisse bedient +
   TrustCache/CSR-Gate braucht.
5. **Instantiierung:** `+[IOGPUMetalDevice registerAcceleratorService:]`,
   `-[IOGPUMetalDevice initWithAcceleratorPort:options:]` und die Validierung
   `[newDevice conformsToProtocol:@protocol(MTLDeviceSPI)]` sind Strings der Stock-Metal-Cache `[host]`.
   Der Plug-in-Device-State muss **`MTLDeviceSPI`-konform** sein (Host:
   `conformsToProtocol(MTLDeviceSPI)=1` für `AGXG16CDevice`).

### 1.2 Die zwei Integrationsmodi (wichtige Architektur-Weiche für Route A)

| | Modus A: `IOGPUMetalDevice`-Subclass | Modus B: `_MTLDevice`-Subclass (Malum Pi-5) |
|---|---|---|
| Host-Belege | `AppleParavirtDevice` (otool: superclass `IOGPUMetalDevice`, 180 Methoden, `setupCompiler`, `newTileVariantWithCompilerOutput:…`) `[host]`; AGX-Kette `AGXG16CDevice → AGXG16XFamilyDevice → IOGPUMetalDevice → _MTLDevice → NSObject` (Live-Probe) `[host]` | `RavynV3DMTLDevice : _MTLDevice` (`MalumV3DMetal.m:974`) `[repo]`; Porting-Guide-Regeln `[repo]` |
| Kernel-Anforderung | Volle **private IOGPU-User-Client-SPI**: `IOGPUDeviceCommPage`, `IOGPUClientSharedGlobalRO`, `IOGPUDeviceConfigData`, `IOGPUNewResourceArgs/Data`, `IOGPUDeviceNewCommandQueueArgs` (`argsSize >= sizeof(sIOGPUDeviceNewCommandQueueArgs)`), Dirty-Rings (`IOAcceldirtyRingRO/RW`, `IOAccelDirtyResourceCommand`), `IOGPUMTLFence`, `IOGPUAddressRange`, `GPUResourcePinningLocation` — alles Strings der AGX-Cache `[host]` | Eigener User-Client mit **freien Selektoren** (Pi-5: `0..7` + FB-Selektoren `9/10`, `clientMemoryForType(0xFB00)`) genügt, da die Device-Klasse die gesamte MTLDeviceSPI-Oberfläche selbst implementiert `[repo]` |
| Aufwand/Risiko | „Sein Stock", aber reverse-engineering der privaten, versionsabhängigen IOGPU-ABI (KDK/vma2-Kernelcache nötig) → **[open]** | Bewiesen auf 27.2.1 (Pi-5, Projektangabe `[repo]`); Metal akzeptiert die Device-Klasse nur als Plug-in-Objekt, nicht als vollwertigen IOGPU-Client |

**Empfehlung für den Bericht/Ziel:** Route A startet mit **Modus B** (Pi-5-Beweis trägt; kernelseitig
trotzdem `IOGPU`-Subclass für Discovery, wie `malum_v3d_service.cpp` es tut), hält **Modus A** als
langfristiges Ziel offen. Die IOGPU-SPI-Strukturen aus §1.2 sind die Spec, die man für Modus A
reverse-engineeren müsste.

### 1.3 Feature-Gating: was Stock-Metal liest/assertet

Strings der Stock-Caches (Metal.framework + AGX-Treiber) `[host]`: `featureProfile`, `supportsFamily:`,
`supportsFamily:withFamilyArray:count:`, `supportsFeatureSet:`, `featureProfile:supportsFeatureSet:`,
`argumentBuffersSupport`, `readWriteTextureSupport`, `initFeatureQueries`, `maxIndirectBuffers`,
`supportsFamilySharing`, `supportsFamilySharingFeatureDescriptor`, `registerAcceleratorService:`,
Assert-String **`_limits.maxIndirectBuffers > 0`**, sowie die große Limits-Struktur (`maxIndirectBuffers`,
`maxComputeThreadgroupMemory`, `maxBufferLength`, `maxTextureWidth2D`, …). Assertion-Formatierungen
`supportsFamily(apple%d)`, `supportsFamily(mac2)` `[host]`.

**Host-Messwerte (M4 Max, 27.2/26B118, Live-Probe) — was ein echtes Gerät 27.x reportet:**

| Property | Host-Wert (M4 Max) | Malum Pi-5 (Tier 1, `[repo]`) | Anmerkung |
|---|---|---|---|
| `featureProfile` | **11** (0xb) | **10001** (0x2711) | gerätespezifisches internes Profil; keine normale Kunde — beide Werte funktionieren auf 27.x (Host gemessen; Pi-5 = Projektangabe) |
| `argumentBuffersSupport` | 1 | 1 | Tier 1 = 1; Tier 2 → `maxIndirectBuffers`-Assert `[repo]` |
| `readWriteTextureSupport` | **2** | 1 | 1 ist der dokumentierte sichere Wert; Host zeigt, dass 2 vorkommt |
| `supportsFamily:` | Apple1..6 (1001–1006) ✓, Mac1..2 (2001–2002) ✓, Mac3 (2003) ✗, Common1..3 (3001–3003) ✓, Common4 (3004) ✗, 4001 ✗ | Apple1..4, Mac1..2, Common1..3 | Malums Satz ist eine **echte Teilmenge** des Host-Verhaltens → konsistent/sicher |
| `architecture.name` | `applegpu_g16s` | `applegpu_g13g` (gefaked) | Architektur-String frei wählbar, aber konsistent zur Familie halten |
| `maxThreadgroupMemoryLength` | 32768 | 32768 | identisch |
| `conformsToProtocol(MTLDeviceSPI)` | 1 | (implizit via `conformsToProtocol:`-Override, `MalumV3DMetal.m:5388`) | **Pflicht** |
| Device-Klassen-Kette | `AGXG16CDevice → AGXG16XFamilyDevice → IOGPUMetalDevice → _MTLDevice` | `RavynV3DMTLDevice → _MTLDevice` | Modus B überspringt `IOGPUMetalDevice` bewusst |

**„Sichere" Tier-1-Werte für A690 (Verallgemeinerung der Pi-5-Fakte, host-konsistent):** `featureProfile`
= beliebiger konsistenter Wert (10001 bewährt), leeres `initFeatureQueries`, `argumentBuffersSupport=1`,
`readWriteTextureSupport=1`, `supportIndirectCommandBuffers=NO`, `supportsFamily:` nur Apple1..4 + Mac1..2
+ Common1..3 (nicht Apple5+/Metal3/Apple6+ advertise, bevor die Limits wirklich erfüllt sind),
`maxIndirectBuffers` nur >0 wenn Indirect-Command-Buffers tatsächlich implementiert. Alles andere explizit
`NO`/0 — Stock-Metal assertet (`_limits.maxIndirectBuffers > 0`) statt zu degradieren `[host]`+`[repo]`.

**Legacy-Property-Warnung:** `IOAcceleratorTypes` (von Malum gesetzt, `malum_v3d_service.cpp:358`) kommt in
**keiner** der 27.2-Userspace-Caches (Metal/AGX/IOGPU) vor `[host]` — es ist eine legacy-IOAccelerator-Ära-
Property; für den IOGPU-Pfad vermutlich wirkungslos, schädlich aber auch nicht. **[open]** ob irgendetwas
in 27.x es noch liest (Kernelcache nicht auf dem Host einsehbar).

---

## 2. AIR→ISA-Lowering-Architektur im Stock-Stack

Host-Befund (Cache-Strings, `[host]`):

```
MSL-Quelle ──► MTLCompilerService.xpc (XPC, sandbox: com.apple.MTLCompilerService.sb,
               multi-instance, dlopen't MTLCompiler.framework)
                     │
                     ▼
               MTLCompiler.framework (Versions/32023 + /32024, LLVM-basiert,
               "metalfe-32023.922"; MTLCompilerBuildRequest[WithOptions|WithSerializedBitcode],
               "GPU Control Flow Lowering", "GPU PIC Lowering", SelectionDAG-Internas)
                     │  AIR (air64_v29-apple-macosx27.2.0; Host: SkyLightShaders.air64.metallib
                     │  + QuartzCore/default.metallib tragen genau diese AIR-Version)
                     ▼
   ┌─────────────────────────────────────────────────────────────┐
   │ Geräteseitiges Lowering (zwei Pfade):                        │
   │  (a) AGX: AGXCompilerCore.framework ("AIR Legalizer",        │
   │      "AIR Binary Optimizer", "AIR Native Translator Driver", │
   │      "AIR Target Info", "AIR device lowering config",        │
   │      per-Generation-.ds-Blobs in ds/, AGX_*-EnvVars)         │
   │  (b) Compiler-Plug-in: MTLCompiler nimmt pluginPath          │
   │      (-[MTLCompiler initWithTargetData:cacheUUID:pluginPath: │
   │       device:compilerFlags:fallbackDeviceFeatureProfile:]);  │
   │      Plug-in-ABI = AIRNT*: AIRNTInit,                        │
   │      AIRNTInitCompilationContext, AIRNTEmitBuiltinExecutable-│
   │      Image, AIRNTEmitDylibImageWithModuleRef,                │
   │      AIRNTEmitPipelineImage(WithModuleRef), AIRNTDispose*,   │
   │      AIRNTSupportsThreads; "Compiler plugin %s is not        │
   │      registered with the MTLCompilerObject"                  │
   │      Beispiel: libAppleParavirtCompilerPluginIOGPUFamily.    │
   │      dylib (im Paravirt-Bundle referenziert)                 │
   └─────────────────────────────────────────────────────────────┘
```

**Antwort auf Frage 3:** Das AIR→Hardware-ISA-Lowering passiert **im Treiber/plug-in-seitig**, nicht in
`Metal.framework` selbst und nicht im XPC-Service. `MTLCompilerService`/`MTLCompiler` sind der
Quelle-nahe Frontend-Teil (MSL→AIR, plus Build-Requests); das Lowering auf Geräte-Seite lebt im AGX-Treiber
(`AGXCompilerCore`) bzw. beim Paravirt-GPU im **Compiler-Plug-in-Dylib** über die `AIRNT*`-Schnittstelle.
Für Malum heißt das:

- **Zu implementierendes Interface:** ein Compiler-Plug-in, das (i) über den Device-`pluginPath` geladen
  wird und (ii) die `AIRNT*`-Emit-Schnittstelle (`AIRNTEmitPipelineImage*` etc.) bereitstellt — oder
  äquivalent: vorab kompilierte Binaries direkt aus dem Plug-in-Bundle ausliefern (Pi-5-`air2v3d`-Muster:
  33/33 SkyLight-Shader offline `[repo]`).
- **Frontend:** existiert bereits in `malum-metal/air/` (HakiOS-AIR-Frontend, MIT, via DarwinTV auf Mesa 27
  portiert; `airspec.c`/`spec_batch.py`) `[repo]`, `[oss]`.
- **Backend für A6xx:** AIR→NIR→IR3→PM4. Referenzen: Mesa freedreno/ir3 `[oss]`, HakiOS `arcturus`
  (A6xx/A7xx, `check-a6xx.py` mit 1652 Mesa-Registerkonstanten, `fake_gpu`-PM4-Interpreter) `[oss]`,
  `UniXNU/NativeMetal` (nur A740/A750, Struktur ja) `[oss]`. **Nicht** übertragbar: die A7xx/a8xx-
  Register/PM4-Tabellen selbst.
- **[open]** Das exakte `AIRNT*`-Vtable-/Registrierungsformat (wie `MTLCompilerObject`-Registrierung,
  Argumentlayout, AIR-Version-Handshake „Failed to upgrade AIR version.") ist privat und
  versionsabhängig; nur über KDK/vma2-Reversing oder das Paravirt-Plug-in-Dylib (Cache-File 44,
  analysierbar) greifbar.
- **[open]** Ob Stock-Metal 27.x auf `vma2` überhaupt den `MTLCompilerService`-Pfad für Fremd-GPUs
  verlangt oder ein Plug-in ohne Compiler-Service (nur Emit-Binaries) auskommt — der Pi-5-Pfad (offline
  kompilierte QPU-Binaries, kein Compiler-Service) spricht für das Zweitere `[repo]`.

---

## 3. Kleinstes verifizierbares Headless-Compute-Meilenstein + Validierung

**Host-verifizierter Device-Zugriff ohne Display** `[host]`: Stock-Metal warnt explizit: *„Use of
MTLCreateSystemDefaultDevice is not supported for non-interactive (commandline or daemon) apps. Use
MTLCopyAllDevices(WithObserver) instead."* — mein Probe hat `MTLCopyAllDevices` → `objectAtIndex:0` →
`newCommandQueue` headless erfolgreich ausgeführt (Queue-Klasse `AGXG16XFamilyCommandQueue`). **Alle Malum-
Headless-Tests müssen `MTLCopyAllDevices` verwenden, nicht `MTLCreateSystemDefaultDevice`.**

Meilenstein-Kette (aufsteigend, jeder Schritt mit eigenem Gate — angelehnt an den P2/P3-Plan `[repo]`):

1. **G-A690 (Kernel, bereits im Plan):** bounded PM4-Submit schreibt Sentinel/Fence-Wert in GPU-zugänglichen
   BO; Readback ≠ CPU-Init-Wert. Ohne diesen Schritt keine GPU-Execution-Behauptung.
2. **M1 — Device-Discovery headless:** `MTLCopyAllDevices` liefert genau eine Device;
   `name`/`registryID`/`architecture`/`featureProfile`/`supportsFamily:`-Werte wie in §1.3-Tabelle;
   `conformsToProtocol(MTLDeviceSPI)`=YES. *Validierung:* Probe wie oben (läuft host-seitig bereits; auf
   Q8B wäre es Board-Evidenz).
3. **M2 — Buffer-I/O ohne Shader:** `newBufferWithBytes:` → `MTLBlitCommandEncoder`
   `copyFromBuffer:toBuffer:` (oder Fill) → `commit`/`waitUntilCompleted` → `getBytes` → Vergleich gegen
   Quelle. *Validierung:* Byte-genaue Vergleich + Negativfälle (überlange Copy, invalid Offset → korrekter
   Fehler, kein Crash).
4. **M3 — Echtes Compute:** kleiner `MTLComputeCommandEncoder`-Dispatch (z. B. SAXPY/Fill über A690-PM4),
   Readback gegen CPU-Referenz über **mehrere** Inputs (verschiedene Längen/Alignment/Threadgroup-Größen).
   *Validierung:* GPU-Output ≠ CPU-Stale-/Zero-Buffer und == Software-Referenz (genau das G-User-Gate aus
   dem Plan `[repo]`); dazu Timeout-/Hang-Test mit erzwungenem Reset.
5. **M4 — Fehlerpfade:** invalid BO/Handle/Stale-Handle, Integer-Overflow in Offsets, Timeout bei hangender
   GPU → explizite Fehler, sauberes Unwind, keine partial leaks (AGENTS.md §3/§4).

**Warum das „kleinste verifizierbare" ist:** M1–M3 brauchen weder WindowServer noch Display noch
Shader-Compiler-Abdeckung — nur Device-Plug-in + BO/Submit/Readback. Die Korrektheitsvalidierung ist rein
deterministisch (Referenzvergleich), ohne Screenshots/Pixel-Ästhetik.

---

## 4. Was WindowServer/CoreAnimation zusätzlich braucht

Host- und Repo-Befunde zusammen (`[host]`/`[repo]`):

1. **Metal-Device + Compiler-Abdeckung für den Compositor-Stack:** WindowServer lädt drei Bibliotheken:
   QuartzCore `default.metallib` (188 MB Fat; AIR-Slice), `SkyLightShaders.air64.metallib`, MPSImage
   `default.metallib`; baut ~105 Render-Pipelines; CoreAnimation-Compositing = zwei Uber-Shader
   `fixed_vert_lph_{spc,gen}`/`fixed_frag_lph_{cpf,cph}` (bis 60 Function Constants), Liquid Glass =
   `glass_background_*_lph` + `variable_blur_*`/`downsample_*`-Kette `[repo]` (air/README). Host
   bestätigt: beide Metallibs tragen `air64_v29-apple-macosx27.2.0`, „Apple metal version 32023.922"
   `[host]`. **Ohne AIR→ISA-Lowering für diese Shader-Set (oder ein CPU-Compositor-Fallback wie Pi-5
   v25–v32) gibt es keinen Desktop.**
2. **Submit-Pfad + Synchronisation:** Stock nutzt `IOGPUMetalIOCommandQueue`, `IOGPUMTLFence`,
   Dirty-Rings, `IOGPUNotificationQueue`, Shared-Events (`IOGPUCommandQueueSignalSharedEvent`/
   `WaitSharedEvent`, `encodeSignalEvent:`/`encodeWaitForEvent:`) `[host]`; Malum Pi-5 ersetzt das durch
   eigenen Submit + `userDictionary`/Fallback-Mechanismen `[repo]`. CoreAnimation braucht
   kommandobuffer-Completion-Callbacks und Event-Sync gegen den Present-Takt.
3. **IOSurface Zero-Copy:** `newTextureWithDescriptor:iosurface:plane:` + `IOSurfaceRoot`; Pi-5 mapped
   IOSurface-Planes direkt (Plan-1-Alpha für `RGB10A8_2P_XR10`) `[repo]`. Host: `IOGPUSurfaceMTL`-Klassen
   im IOGPU-Family `[host]`.
4. **Scanout/Framebuffer:** Auf Apple Silicon läuft Scanout über **DCP** (`AppleDCP*`, `AppleDPDisplay*`,
   `AppleDisplayCrossbar`, `IOMobileGraphicsFamily-DCP`, ioreg: `IOMobileFramebufferShim`;
   `IOAccelDisplayPipe` in der IOGPU-KPI) `[host]`. **Q8B hat kein DCP** → der Pi-5-Weg gilt: eigener
   `IOBootFramebuffer`/IOMFB-Dienst + Framebuffer-Selektoren (`GET_FB_INFO`,
   `clientMemoryForType(0xFB00)`) + später DP-Controller-Treiber (Treiber-Verträge §4: CH7218A treiberlos,
   Malum braucht eigenen DP-Controller-Treiber) `[repo]`. WindowServer braucht zusätzlich
   Display-Power-Management/Timing (CVDisplayLink-Quelle) — **[open]** welche Quelle 27.x auf einem
   Nicht-DCP-System akzeptiert.
5. **Prozess-Kontext:** WindowServer läuft als `_windowserver` in einer GUI-Session; Pi-5-Shim:
   `initWithAcceleratorPort:options:` gibt für Nicht-WindowServer `nil` zurück (CPU-Fallback für
   IconServices/Dock/etc.), außer `RAVYN_METAL_APP` gesetzt — ein bewusstes, dokumentiertes
   Bring-up-Shim-Muster `[repo]`. Für Route A gilt: dieser Shim ist experimental, eng begrenzt und mit
   Entferungskriterien zu kennzeichnen (AGENTS.md §3).
6. **Vertrauenskette:** Bundle muss über `KernelExtensionManagement`-Trust bestehen (§1.1) +
   TrustCache-Eintrag (Pi-5: CDHash-Injection in Module 0) `[repo]`; auf `vma2` zusätzlich die dortigen
   AMFI-Patches (Porting-Guide §3.3/§5) — **[open]** ob die Trust-Prüfung für `/Library/GPUBundles` auf
   einem unsealed `vma2`-Root ohne weitere Patches durchläuft.

---

## 5. Offene Fragen

1. **IOGPU-User-Client-ABI (Modus A):** exakte Selektoren, `IOGPUDeviceCommPage`-Layout,
   `IOGPUNewResourceArgs`-Semantik, Fence-/Dirty-Ring-Protokoll — privat, versionsabhängig; nur via
   KDK/vma2-Kernelcache-Reversing oder das Paravirt-Plug-in-Dylib (Cache-File 44) zugänglich.
2. **`AIRNT*`-Plug-in-Vertrag:** Registrierung bei `MTLCompilerObject`, Argument-/Vtable-Layout,
   AIR-Version-Handshake; ob ein Fremd-GPU-Plug-in ohne Apple-Compiler-Service (nur Emit-Binaries)
   funktioniert.
3. **`IOAcceleratorTypes`/`featureProfile`-Semantik:** wer liest 27.x diese Properties noch
   (Kernelcache-seitig)? Warum akzeptiert Metal `featureProfile=10001` (Pi-5) und 11 (Host) gleichwertig —
   gibt es interne Schwellen?
4. **`_MTLDevice`-Subclass auf `vma2` 26B131:** Pi-5-Beweis ist 27.2.1-Hardware (Projektangabe); gegen das
   echte 26B131-Kernelcache/Metal-Binaries verifizieren (analog Treiber-Verträge §6.4).
5. **A690-Compiler-Abdeckung:** ir3/PM4-Coverage für das WindowServer-Shader-Set (Uber-Shader + Glass-
   Kette); Hang-/Recovery-Verhalten (q8b-kuda berichtet DeviceLost/Hangs bei Submissions >0,3–0,5 s
   `[forum]`) — Recovery-Design vor App-Exposition (Plan §5).
6. **Display-Timing ohne DCP:** CVDisplayLink-/VRR-Quelle und IOMFB-Transaction-Modell für
   WindowServer-Scanout auf Q8B.
7. **Trust/Signierung auf `vma2`:** besteht die `KernelExtensionManagement`-Prüfung für ad-hoc-signierte
   Bundles im Malum-TrustCache-Schema ohne zusätzliche Patches.
8. **`readWriteTextureSupport=2` vs. 1:** Host zeigt 2; ob Stock-Client (SkyLight/QuartzCore) auf 2 setzt
   oder nur 1 erwartet, ist offen — 1 bleibt der sichere Startwert.

---

## 6. Quellenliste

**Host-Live-Inspektion (macOS 27.2/26B118, arm64, M4 Max) `[host]`:**
- `/System/Library/Extensions/`: `IOGPUFamily.kext` (Info.plist 162.16.1), `IOAcceleratorFamily2.kext`
  (491), `IOGraphicsFamily.kext`, `IOMobileGraphicsFamily(-DCP).kext`, `AppleDisplayCrossbar(.DP)`,
  `AppleDPDisplay*`, `AppleParavirtGPUIOGPUFamily.kext` (Personality, o. g.),
  `AppleParavirtGPUMetalIOGPUFamily.bundle` (Info.plist `NSPrincipalClass=AppleParavirtDevice`; Mach-O:
  superclass `IOGPUMetalDevice`, 180 Methoden, `setupCompiler`), `AGXMetal{13_3,G13X..G19P}.bundle`
  (Info.plist `NSPrincipalClass=AGXPrincipalDevice`, MacOS/ leer — Binaries im Cache),
  `AppleVirtualGraphics.kext` (legacy PCI-FB), `IOAccelerator2D.plugin`.
- `/System/Library/Frameworks/Metal.framework/`: `XPCServices/MTLCompilerService.xpc` (Info.plist
  `com.apple.MTLCompilerService`, XPC!, Sandbox `com.apple.MTLCompilerService.sb`; Binary dlopen't
  `MTLCompiler.framework`), `Resources/{default,MTLECBE,MTLMeshShaderEmulator,MTLBVHBuilder}.metallib`,
  `MTLRaytracingRuntime.rtlib`.
- `/System/Library/PrivateFrameworks/`: `MTLCompiler.framework` (Versions/32023+32024,
  `libMTLCompilerHelper.dylib`), `AGXCompilerCore.framework` (`ds/` per-gen `.ds`-Blobs,
  `agxa_compiler_hash`), `IOGPU.framework`, `IOAccelerator.framework`, `SkyLight.framework`
  (`WindowServer`, `SkyLightShaders.air64.metallib`), `MetalSerializer`, `GPUCompiler`,
  `MLCompilerServices`.
- dyld-Shared-Cache (`/System/Volumes/Preboot/Cryptexes/OS/System/Library/dyld/`): File 05 (Metal+IOGPU+
  IOAccelerator-KPI: `MetalPluginName`, `MetalPluginClassName`, `deviceNameMatch`, `featureProfile`,
  `_limits.maxIndirectBuffers > 0`, `MTLDeviceSPI`-Check, `registerAcceleratorService:`,
  `initWithAcceleratorPort:options:`, `MTLCopyAllDevicesWithObserver`+Non-Interactive-Warnung,
  IOGPU/IOAccel-KPI-Klassen, Quellenpfade `IOGPUDeviceRef.c`/`IOGPUCommandQueue.c`/`IOAccelResourceRef.c`);
  File 03 (Trust-Pfad: `KernelExtensionManagement`, `/Library/GPUBundles`, `/System/Library/Extensions`,
  `/AppleInternal/Library/Extensions`, `%s/%s.bundle`, team-id/signing-id); File 26.dyldreadonly (AGX-
  Treiber: `MTLIOAccelDevice<MTLDeviceSPI>`, `IOGPUMetalIOCommandQueue`, `IOGPUMTLFence`,
  `IOGPUNewResourceArgs`, `IOGPUDeviceNewCommandQueueArgs`, `IOGPUDeviceCommPage`,
  `IOGPUClientSharedGlobalRO`, `IOGPUDeviceConfigData`, Dirty-Rings, Limits-Struktur, Feature-Gating-
  Selektoren); File 36 (MTLCompiler: `MTLCompilerBuildRequest*`, `MTLBuildOpaqueRequestWithAIRNT`,
  `AIRNT*`-Plug-in-ABI, „Compiler plugin %s is not registered with the MTLCompilerObject"); File 38
  (AGXCompilerCore: „AIR Legalizer", „AIR Native Translator Driver", „AIR device lowering config",
  `AGX_*`-EnvVars); File 44 (`libAppleParavirtCompilerPluginIOGPUFamily.dylib`).
- `ioreg`: `AGXAcceleratorG16X` (Voll-property-Set, o. g.), `IOGPUSurfaceMTL`, `IOGPUGLDrawableUserClient`,
  `IOMobileFramebufferShim`; `ps`: laufende `MTLCompilerService`-Instanzen + `WindowServer`
  (`_windowserver`).
- Eigener Live-Probe (`metal_host_probe`, kompiliert/ausgeführt auf diesem Host): Device-Kette
  `AGXG16CDevice → AGXG16XFamilyDevice → IOGPUMetalDevice → _MTLDevice`, `featureProfile=11`,
  `argumentBuffersSupport=1`, `readWriteTextureSupport=2`, `maxThreadgroupMemoryLength=32768`,
  `architecture.name=applegpu_g16s`, `supportsFamily` 1001–1006/2001–2002/3001–3003 = YES, Rest NO,
  `MTLDeviceSPI`-Konformität YES, `MTLCopyAllDevices` headless OK.

**Malum-intern `[repo]` (Projektangaben, hier nicht hardwareverifiziert):**
`docs/MACOS-27-PI5-PORTING-GUIDE.md` (M11/M12: IOGPU-Subclassing, `_MTLDevice`-Tier-1-Regeln,
Bundle-Installation, TrustCache), `docs/ARM64E-PI5-TRANSLATION-ARCHITECTURE.md` §18.10,
`docs/research/2026-12-19-q8b-stock-macos-driver-contracts.md`,
`docs/research/2026-12-19-macos-arm64-ecosystem.md` §6,
`docs/superpowers/plans/2026-12-19-pddrmmsm-q8b-gpu-port.md` (P2–P4, G-A690/G-User/G-Metal),
`malum-kext/malum_v3d_service.cpp` (Properties + Selektoren 0..7/9/10/0xFB00),
`malum-metal/MalumV3DMetal.m` (`_MTLDevice`-Subclass, Feature-Getter, `applegpu_g13g`),
`malum-metal/build_metal_bundle.py` (Universal-Bundle, `NSPrincipalClass`),
`malum-metal/air/README.md` (AIR-Frontend-Provenienz, WindowServer-Shader-Set),
`malum-metal/metal_probe.m`.

**Open Source `[oss]`:** Mesa freedreno/ir3 + Turnip (A6xx-Compiler-Referenz), HakiOS `arcturus`
(`check-a6xx.py`, `fake_gpu`), DarwinTV `tools/gpu/air/` (MIT), PureDarwin `PDDRMmsm` (nur Hardware-Logik,
nicht Apple-ABI), `UniXNU/NativeMetal`/`AdrenoPM4`/`AdrenoFirmware` (Struktur, A7xx-spezifisch), XNU-OSS
`iokit/` (keine IOGPU/Metal-Teile).

**Forum/Community `[forum]`:** q8b-kuda/Vulkan-Berichte (Adreno-690-Hangs/DeviceLost, ~59,3 GB/s,
~1232 GFLOP/s) — via Ökosystem-Doku §10.4 zitiert, nicht selbst geprüft.

**Nicht ausgeführt / Grenzen:** Keine Q8B-Hardware, kein Q8B-Boot, keine GPU-Ausführung auf Q8B. Keine
Reversing-Arbeit am vma2-Kernelcache (26B131) — Host ist 26B118. Die Paravirt-Compiler-Plug-in-Dylib
(Cache-File 44) wurde nur lokalisiert, nicht disassembliert. Alle „verifiziert"-Aussagen oben meinen
ausschließlich den Host (Apple-GPU) bzw. zitierte Projekt-/Community-Quellen.