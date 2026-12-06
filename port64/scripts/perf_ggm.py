#!/usr/bin/env python3
"""port64 performance plan, phase 1: settings in the game's own (already converted) globalgamemanagers.

  * PlayerSettings.gpuSkinning -> 1: skin the fighter meshes on the GPU instead of the main/render
    thread (Unity falls back to CPU skinning where the device cannot do it).
  * PlayerSettings.m_StackTraceTypes: Log and Warning -> None. Every Debug.Log otherwise captures a
    script stack trace. Error, Assert and Exception keep theirs. The client (TekkenOnline Perf.cs)
    can switch the stack traces back on at runtime with `stacktraces=1` in tekkenoffline/perf.txt.

Nothing that touches game logic is changed (the fixed timestep, quality levels and frame cap stay).
Usage: perf_ggm.py <data40/globalgamemanagers> <out/globalgamemanagers>
"""
import sys

import UnityPy

LOG_TYPES = ['Error', 'Assert', 'Warning', 'Log', 'Exception']  # UnityEngine.LogType order


def main(src, dst):
    sf = list(UnityPy.load(open(src, 'rb').read()).files.values())[0]
    ps = [o for o in sf.objects.values() if o.class_id == 129]
    assert len(ps) == 1, "expected one PlayerSettings"
    d = ps[0].read_typetree()
    before = (d['gpuSkinning'], list(d['m_StackTraceTypes']))
    d['gpuSkinning'] = True
    st = list(d['m_StackTraceTypes'])
    for name in ('Warning', 'Log'):
        st[LOG_TYPES.index(name)] = 0          # StackTraceLogType.None
    d['m_StackTraceTypes'] = st
    ps[0].save_typetree(d)
    open(dst, 'wb').write(sf.save())
    chk = [o for o in list(UnityPy.load(open(dst, 'rb').read()).files.values())[0].objects.values()
           if o.class_id == 129][0].read_typetree()
    print("gpuSkinning", before[0], "->", chk['gpuSkinning'])
    print("m_StackTraceTypes", before[1], "->", list(chk['m_StackTraceTypes']))
    assert chk['gpuSkinning'] and list(chk['m_StackTraceTypes']) == st


if __name__ == '__main__':
    main(sys.argv[1], sys.argv[2])
