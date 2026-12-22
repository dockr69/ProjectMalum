# Code from UniXNU-sheng

Copied from https://github.com/UniXNU/UniXNU-sheng, commit `2b4662bca3615c412d73f565cc78d0d57639986e`
(`package/`), under BSD-2-Clause-Patent (`LICENSE` here, copyright 2026 UniXNU contributors):

| File | What it is |
| --- | --- |
| `QcomGlink.c`, `QcomGlink.h` | GLINK over a pair of SMEM FIFOs: version handshake, channels, intents, data |
| `QcomSmem.c`, `QcomSmem.h` | SMEM partitions: find items, allocate the ones the apps side owns |
| `QcomSmp2p.c`, `QcomSmp2p.h` | SMP2P items: outbound entries, inbound checks |
| `ShengAudioReach.c`, `ShengAudioReach.h` | APM, PRM and shared memory endpoint packets, answer parsing (its sheng graphs are not used here) |
| `ShengGpr.c`, `ShengGpr.h` | GPR packet codec and the APM readiness query |

Kept as close to UniXNU as possible so later fixes can be compared and taken. Local changes, all against a remote
that rewrites shared memory:

- `QcomGlink.c/.h`: each side keeps the FIFO index it owns (TX head, RX tail) in `QcomGlinkFifo.own` and only
  publishes it to SMEM. UniXNU read it back from SMEM before every use, so an ADSP that rewrote it between the
  room check and the copy could steer our writes and reads. Test: `glink_owns_its_indices`.
- `QcomSmem.c`: the walk and the allocation check the partition's free marks against its size before using them;
  UniXNU checked them once at lookup, so a mark moved later could put an allocation past the partition. An item's
  size and padding are read once (the find used to read them again after the walk checked them), and marks, sizes
  and paddings must be 4-byte multiples, so no 32-bit access to the device mapping is unaligned.
  Tests: `smem_free_marks_stay_inside`, `smem_unaligned_is_corrupt`.

Host tests: `tests/test_qcom_unixnu.py`.

Not in the kext build yet (the Q8B ADSP glue comes after the board logs). When it goes in: these files make their
memory barriers only with `KERNEL` defined (`#if defined(__aarch64__) && defined(KERNEL)`), so the kext must
compile them with `-DKERNEL`, or the SMEM writes lose their ordering on the board.
