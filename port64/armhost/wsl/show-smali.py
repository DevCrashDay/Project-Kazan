import os
import io
p = (os.path.normpath(os.path.join(os.path.dirname(os.path.abspath(__file__)), '../../..')) + '/game/decoded/tekken/smali/com/unity3d/player/UnityPlayer$e$2.smali')
lines = open(p, encoding='utf-8').read().splitlines()
for i, l in enumerate(lines[55:150], start=56):
    print(i, l)
