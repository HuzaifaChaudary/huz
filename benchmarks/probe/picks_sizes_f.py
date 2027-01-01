#!/usr/bin/env python3
"""picks_sizes.py for a heapsort of floating-point numbers."""
import os, pathlib, runpy
os.environ["SORT"] = "picks_sortf.huz"
runpy.run_path(str(pathlib.Path(__file__).resolve().parent / "picks_sizes.py"), run_name="__main__")
