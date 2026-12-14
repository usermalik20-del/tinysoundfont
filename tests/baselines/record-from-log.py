#!/usr/bin/env python3
"""Write audio baselines from a run-tests.sh log.

The hardening suite prints one line per lane when a reference is missing:

    RECORD: baselines/<file>.txt does not exist yet - audio hash is <hash>

Run one recording lane per platform/compiler (see README.md) and feed each log
here. Only hashes that the log actually reported are written; nothing is inferred
or copied from another platform.

usage: record-from-log.py LOG [LOG ...]
"""

import re
import sys
from pathlib import Path

BASELINES = Path(__file__).resolve().parent
RECORD = re.compile(r"RECORD: baselines/(?P<name>[\w.\-]+\.txt) does not exist yet - audio hash is (?P<hash>[0-9a-f]{16})")


def main(argv):
    if len(argv) < 2:
        print(__doc__.strip().splitlines()[-1], file=sys.stderr)
        return 2
    written = 0
    for log in argv[1:]:
        text = Path(log).read_text(errors="replace")
        matches = RECORD.findall(text)
        if not matches:
            print(f"{log}: no RECORD lines found", file=sys.stderr)
        for name, digest in matches:
            target = BASELINES / name
            previous = target.read_text().strip() if target.exists() else None
            if previous == digest:
                print(f"{name}: unchanged ({digest})")
                continue
            target.write_text(digest + "\n")
            state = "updated" if previous else "recorded"
            print(f"{name}: {state} {digest}" + (f" (was {previous})" if previous else ""))
            written += 1
    print(f"{written} baseline file(s) written")
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
