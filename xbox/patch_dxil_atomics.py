#!/usr/bin/env python3
"""Make the prebuilt Mesa NIR library declare atomic operations as what they are: writes.

Usage: patch_dxil_atomics.py <lib> [<lib> ...]

Up to 25.3 Mesa's list of DXIL functions (src/microsoft/compiler/dxil_function.c) has dx.op.atomicBinOp and
dx.op.atomicCompareExchange as "readnone", so a driver may leave out those whose result isn't used. On Xbox "or" and
"compare and exchange" then do nothing ("add" was seen to work).
Mesa has corrected it since (d2d004808, "Fix intrinsic memory-effect attributes"); this makes the same change to those two.

The list is a table of { name, return, parameters, attribute }: three pointers (empty until it's linked) and a number, 32 bytes
in all. It's found by the numbers of all its entries in order. Anything but one table in each library is an error.
"""

import re
import struct
import sys

NONE, NO_DUPLICATE, NO_UNWIND, READ_NONE, READ_ONLY = 0, 12, 18, 20, 21

# Every entry in order: how many of the same attribute follow each other.
RUNS = [
    (READ_NONE, 1),  # atomicBinOp
    (READ_ONLY, 3),
    (NO_UNWIND, 1),
    (READ_NONE, 11),
    (NONE, 2),
    (READ_ONLY, 2),
    (READ_NONE, 1),
    (READ_ONLY, 12),
    (NO_UNWIND, 1),
    (READ_NONE, 1),
    (NONE, 2),
    (READ_ONLY, 2),
    (NO_DUPLICATE, 1),
    (READ_NONE, 1),  # atomicCompareExchange, the first of these
    (NONE, 1),
    (READ_NONE, 5),
    (READ_ONLY, 2),
    (READ_NONE, 2),
    (READ_ONLY, 2),
    (READ_NONE, 4),
    (NO_UNWIND, 1),
    (READ_NONE, 5),
    (READ_ONLY, 1),
    (NO_UNWIND, 1),
    (READ_NONE, 2),
    (NO_UNWIND, 11),
    (READ_NONE, 3),
]
ENTRY = 32
ATTRIBUTES = [attribute for attribute, count in RUNS for _ in range(count)]
COMPARE_EXCHANGE = sum(count for _, count in RUNS[:13])
PATTERN = re.compile(
    b".{24}".join(re.escape(struct.pack("<iI", attribute, 0)) for attribute in ATTRIBUTES), re.DOTALL
)


def main() -> int:
    if len(sys.argv) < 2:
        print(__doc__)
        return 1
    for path in sys.argv[1:]:
        data = bytearray(open(path, "rb").read())
        found = [match.start() for match in PATTERN.finditer(data)]
        if len(found) != 1:
            print(f"{path}: {len(found)} tables of DXIL functions instead of 1. Another version of Mesa? See whether it still needs this.")
            return 1
        for entry in (0, COMPARE_EXCHANGE):
            struct.pack_into("<i", data, found[0] + entry * ENTRY, NONE)
        open(path, "wb").write(data)
        print(f"{path}: atomic operations are writes now ({len(ATTRIBUTES)} functions, table at {found[0] - 24})")
    return 0


if __name__ == "__main__":
    sys.exit(main())
