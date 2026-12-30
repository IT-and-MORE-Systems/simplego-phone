#!/usr/bin/env python3
"""Compare the preset file servers of the core with their public source.

    check_file_servers.py Operators/Presets.hs Client/Presets.hs

The two files are read as they are in the repositories
  simplex-chat  src/Simplex/Chat/Operators/Presets.hs           (Flux)
  simplexmq     src/Simplex/FileTransfer/Client/Presets.hs      (SimpleX Chat)
at the commits named in components/simplego_core/xftp/xftp_policy.c. Every
address (key hash, public host, onion host) has to be there and in the core,
with the right operator, in the same order; exit code 1 otherwise.

SPDX-License-Identifier: AGPL-3.0
"""
import re
import sys
from pathlib import Path

CORE = Path(__file__).resolve().parent.parent / "components/simplego_core/xftp/xftp_policy.c"
ADDR = r'"(xftp://[A-Za-z0-9_=-]{43,44}@[^"]+)"'


def main() -> int:
    if len(sys.argv) != 3:
        print(__doc__)
        return 2
    flux = re.findall(ADDR, Path(sys.argv[1]).read_text(encoding="utf-8"))
    simplex = re.findall(ADDR, Path(sys.argv[2]).read_text(encoding="utf-8"))
    want = [("SIMPLEX", a) for a in simplex] + [("FLUX", a) for a in flux]
    have = re.findall(r"\{ XFTP_OP_(\w+), " + ADDR + r" \}", CORE.read_text(encoding="utf-8"))
    bad = 0
    for i in range(max(len(want), len(have))):
        w = want[i] if i < len(want) else None
        h = have[i] if i < len(have) else None
        if w != h:
            bad += 1
            print(f"entry {i + 1}: not the same as the source")
    for op, a in have:
        hosts = a.split("@", 1)[1].split(",")
        if len(hosts) != 2 or not re.fullmatch(r"[a-z2-7]{56}\.onion", hosts[1]):
            bad += 1
            print(f"an entry of {op} has not one public and one v3 onion host")
    print(f"{len(have)} file servers, {len(want)} in the source, {bad} differences")
    return 1 if bad or not have else 0


if __name__ == "__main__":
    sys.exit(main())
