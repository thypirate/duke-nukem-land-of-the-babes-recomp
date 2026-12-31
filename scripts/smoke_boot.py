"""Run hidden and muted for 60 seconds, up to 600 if the expected state is late.

Sample the two-byte code file ID every 10 seconds. With no input, expect 2
(logos, movies or title) at least once. 1 means menus and 0xFFFF means none.
Use --expect-state to change the goal. The shared runner checks clean exit.
"""

import argparse
import importlib.util
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
_spec = importlib.util.spec_from_file_location(
    "port_common_smoke_boot",
    ROOT / "port-common" / "tools" / "smoke_boot.py",
)
shared = importlib.util.module_from_spec(_spec)
_spec.loader.exec_module(shared)

EXE = (
    ROOT / "build-aot" / "Duke_Nukem_Land_of_the_Babes_Recompiled.exe"
    if sys.platform == "win32"
    else ROOT / "build-release" / "Duke_Nukem_Land_of_the_Babes_Recompiled"
)
DISC = ROOT / "disc" / "Duke Nukem - Land of the Babes (USA).cue"
BIOS = ROOT / "bios" / "SCPH1001.BIN"


def main(argv=None):
    ap = argparse.ArgumentParser(add_help=False)
    ap.add_argument("--expect-state", type=lambda value: int(value, 0), default=2)
    own, rest = ap.parse_known_args(argv)
    args = [
        "--exe", str(EXE),
        "--disc", str(DISC),
        "--bios", str(BIOS),
        "--out", str(ROOT / "analysis" / "smoke"),
        "--seconds", "60",
        "--max-seconds", "600",
        "--interval", "10",
        "--quit-wait", "120",
        "--clean-quit",
        "--consecutive", "1",
        "--log-grep", "bios_backend=",
        "--log-grep", "bios phase:",
    ]
    args += ["--watch", "state=0x800703C8:2", "--expect", f"state={own.expect_state}"]
    return shared.main(args + rest)


if __name__ == "__main__":
    sys.exit(main())
