"""Finds XNU's max_rt_quantum, the longest computation thread_policy_set accepts for a real-time thread. It has no
symbol. The check behind THREAD_TIME_CONSTRAINT_POLICY loads it and min_rt_quantum, the word after it:

    ADRP Xh; LDR Wh, [Xh, #max]; ADRP Xl; LDR Wl, [Xl, #max + 4]; CMP Wc, Wn; CCMP Wn, Wh, ...; CCMP Wn, Wl, ...
"""
from __future__ import annotations

import struct

SCAN_BYTES = 0x2000  # the check is inlined 0x440 bytes behind _thread_policy_set in 27.2.1


def _global_word(adrp: int, ldr: int, at: int) -> int | None:
    """The address an ADRP/LDR W pair at `at` loads from; the W register replaces the page."""
    reg = adrp & 0x1F
    if adrp & 0x9F000000 != 0x90000000 or ldr & 0xFFC00000 != 0xB9400000 or ldr & 0x3FF != reg << 5 | reg:
        return None
    pages = (adrp >> 5 & 0x7FFFF) << 2 | adrp >> 29 & 3
    pages -= pages >> 20 << 21
    return (at & ~0xFFF) + (pages << 12) + ((ldr >> 10 & 0xFFF) << 2)


def find_max_rt_quantum(raw: bytes, syms: dict[str, int], virt_base: int) -> int:
    func = syms["_thread_policy_set"]
    code = struct.unpack_from(f"<{SCAN_BYTES // 4}I", raw, func - virt_base)
    found = set()
    for i in range(len(code) - 6):
        a, b, c, d, cmp, first, second = code[i:i + 7]
        at = func + 4 * i
        high, low = _global_word(a, b, at), _global_word(c, d, at + 8)
        if high is None or low != high + 4 or cmp & 0xFFE0FC1F != 0x6B00001F:
            continue
        value = cmp >> 16 & 0x1F  # the computation, compared with the constraint here
        if all(w & 0xFFFF0C10 == 0x7A400000 | (reg & 0x1F) << 16 and w >> 5 & 0x1F == value
               for w, reg in ((first, a), (second, c))):
            found.add(high)
    if len(found) != 1:
        raise RuntimeError(f"expected one real-time limit check in thread_policy_set, found {sorted(map(hex, found))}")
    return found.pop()
