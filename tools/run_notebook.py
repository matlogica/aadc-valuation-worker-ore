#!/usr/bin/env python3
"""Execute a notebook's code cells in order, in THIS process.

Why not nbconvert: it is not installed here, and more usefully, running the
cells in-process means a VS Code debugger attached to this script can break
inside notebook code. Set a breakpoint in a cell body by breaking on the
`exec(...)` line below and stepping in, or use `--cell N` to run up to one cell
and stop.

  python3 tools/run_notebook.py <notebook.ipynb> [--cell N] [--save]

Semantics match "Restart & Run All": one shared namespace, cells in order, stop
on the first failure with the real traceback.
"""
import argparse
import io
import json
import os
import sys
import traceback
from contextlib import redirect_stdout

BOLD, RED, GREEN, RESET = "\033[1m", "\033[31m", "\033[32m", "\033[0m"


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("notebook")
    ap.add_argument("--cell", type=int, default=0,
                    help="stop after this 1-based code cell (0 = run all)")
    ap.add_argument("--save", action="store_true",
                    help="write captured stdout back into <name>-run.ipynb")
    ap.add_argument("--quiet", action="store_true", help="suppress cell banners")
    args = ap.parse_args()

    nb_path = os.path.abspath(args.notebook)
    # Notebooks assume they run from their own directory (relative fixture paths).
    os.chdir(os.path.dirname(nb_path))

    nb = json.load(open(nb_path))
    cells = nb["cells"]
    code = [i for i, c in enumerate(cells) if c["cell_type"] == "code"]

    # `display` is a notebook builtin; provide a print-based stand-in.
    glb = {"__name__": "__main__", "display": lambda *a: [print(x) for x in a]}

    for n, idx in enumerate(code, 1):
        if args.cell and n > args.cell:
            break
        src = "".join(cells[idx]["source"])
        if not src.strip():
            continue
        if not args.quiet:
            print(f"{BOLD}─── cell {n}/{len(code)} ───{RESET}")
        buf = io.StringIO()
        try:
            with redirect_stdout(buf):
                exec(compile(src, f"{os.path.basename(nb_path)} cell {n}", "exec"), glb)
        except BaseException:
            sys.stdout.write(buf.getvalue())
            print(f"{RED}!!! cell {n} FAILED{RESET}")
            traceback.print_exc()
            return 1
        out = buf.getvalue()
        sys.stdout.write(out)
        if args.save:
            cells[idx]["outputs"] = (
                [{"output_type": "stream", "name": "stdout",
                  "text": out.splitlines(keepends=True)}] if out else []
            )
            cells[idx]["execution_count"] = n

    if args.save:
        dest = nb_path[:-6] + "-run.ipynb"
        json.dump(nb, open(dest, "w"), indent=1)
        print(f"\nwrote {dest}")

    ran = args.cell or len(code)
    print(f"\n{GREEN}>>> {ran} cell(s) OK{RESET}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
