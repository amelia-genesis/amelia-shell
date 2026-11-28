#!/usr/bin/env python3
import pathlib
import sys

for out_path in sys.argv[1:]:
    p = pathlib.Path(out_path)
    p.parent.mkdir(parents=True, exist_ok=True)
    p.touch()
