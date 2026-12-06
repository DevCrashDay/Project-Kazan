import os
import sys
p = (os.path.normpath(os.path.join(os.path.dirname(os.path.abspath(__file__)), '../../..')) + '/game/decoded/tekken/smali/com/unity3d/player/UnityPlayer$e$2.smali')
lo = int(sys.argv[1]) if len(sys.argv) > 1 else 95
hi = int(sys.argv[2]) if len(sys.argv) > 2 else 150
for i, l in enumerate(open(p).read().splitlines()[lo:hi], start=lo + 1):
    print(i, l)
