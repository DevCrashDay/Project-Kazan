import os
import sys
p = (os.path.normpath(os.path.join(os.path.dirname(os.path.abspath(__file__)), '../../..')) + '/port64/armhost/host/src/hostlibc.c')
needles = sys.argv[1:]
lines = open(p).read().splitlines()
for i, l in enumerate(lines, start=1):
    if any(n in l for n in needles):
        print(i, l)
