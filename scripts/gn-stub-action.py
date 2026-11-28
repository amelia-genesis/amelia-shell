#!/usr/bin/env python3
import sys
for p in sys.argv[1:]:
    open(p, "a").close()
