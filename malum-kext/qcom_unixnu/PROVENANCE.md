# Code from UniXNU-sheng

Copied from https://github.com/UniXNU/UniXNU-sheng, commit `2b4662bca3615c412d73f565cc78d0d57639986e`
(`package/`), under BSD-2-Clause-Patent (`LICENSE` here, copyright 2026 UniXNU contributors):

| File | What it is |
| --- | --- |
| `QcomGlink.c`, `QcomGlink.h` | GLINK over a pair of SMEM FIFOs: version handshake, channels, intents, data |
| `QcomSmp2p.c`, `QcomSmp2p.h` | SMP2P items: outbound entries, inbound checks |
| `ShengGpr.c`, `ShengGpr.h` | GPR packet codec and the APM readiness query |

Kept as close to UniXNU as possible so later fixes can be compared and taken. One local change:

- `QcomGlink.c/.h`: each side keeps the FIFO index it owns (TX head, RX tail) in `QcomGlinkFifo.own` and only
  publishes it to SMEM. UniXNU read it back from SMEM before every use, so an ADSP that rewrote it between the
  room check and the copy could steer our writes and reads. Test: `glink_owns_its_indices`.

Host tests: `tests/test_qcom_unixnu.py`.

Not in the kext build yet (the Q8B ADSP glue comes after the board logs). When it goes in: these files make their
memory barriers only with `KERNEL` defined (`#if defined(__aarch64__) && defined(KERNEL)`), so the kext must
compile them with `-DKERNEL`, or the SMEM writes lose their ordering on the board.
