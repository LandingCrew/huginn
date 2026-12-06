"""Render the architecture docs' diagrams.

Every docs/architecture/img/src/<name>.d2 becomes docs/architecture/img/<name>.svg.
Needs D2 (https://d2lang.com; `winget install Terrastruct.D2`).

    python -I tools/docs/render_diagrams.py            # render all
    python -I tools/docs/render_diagrams.py 0-update   # only sources whose name starts with this
"""

from __future__ import annotations

import os
import shutil
import subprocess
import sys
from pathlib import Path

REPO = Path(__file__).resolve().parents[2]
SRC = REPO / "docs" / "architecture" / "img" / "src"
OUT = SRC.parent

# One look for every diagram: the neutral theme, ELK layout (straighter
# back-edges than dagre), a little padding.
D2_ARGS = ["--theme", "0", "--layout", "elk", "--pad", "20"]


def find_d2() -> str:
    found = shutil.which("d2")
    if found:
        return found
    local = Path(os.environ.get("LOCALAPPDATA", "")) / "Programs" / "D2" / "d2.exe"
    if local.is_file():
        return str(local)
    sys.exit("d2 not found: install it with `winget install Terrastruct.D2`")


def main() -> int:
    prefix = sys.argv[1] if len(sys.argv) > 1 else ""
    d2 = find_d2()
    sources = sorted(p for p in SRC.glob("*.d2") if p.stem.startswith(prefix))
    if not sources:
        print(f"no .d2 sources in {SRC} matching '{prefix}'")
        return 1
    failed = 0
    for src in sources:
        out = OUT / f"{src.stem}.svg"
        result = subprocess.run([d2, *D2_ARGS, str(src), str(out)], capture_output=True, text=True)
        if result.returncode == 0:
            print(f"ok    {out.relative_to(REPO)}")
        else:
            failed += 1
            print(f"FAIL  {src.relative_to(REPO)}\n{result.stderr.strip()}")
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
