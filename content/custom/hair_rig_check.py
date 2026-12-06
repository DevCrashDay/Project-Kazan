import os
"""Skin every har* mesh in the prefab pose with bundle A and bundle B; report the largest vertex difference.
Also with the hair root scaled 1/1000 (replace item equipped) in B: how far the hair collapses."""
import sys, numpy as np
sys.path.insert(0, (os.path.normpath(os.path.join(os.path.dirname(os.path.abspath(__file__)), '../..')) + r'\toolchain\pylibs'))
import UnityPy
from hair_rig import trs, mat
from se_lib import MeshHandler


def skinned(path, shrink=None):
    env = UnityPy.load(path)
    objs = {o.path_id: o for o in env.objects}
    T = {pid: o.read_typetree() for pid, o in objs.items() if o.type.name == 'Transform'}
    GO = {pid: objs[t['m_GameObject']['m_PathID']].read_typetree()['m_Name'] for pid, t in T.items()}
    par = {pid: (t['m_Father']['m_PathID'] or None) for pid, t in T.items()}
    def world(pid):
        M = np.eye(4)
        while pid:
            L = trs(T[pid])
            if shrink and GO[pid] == shrink:
                L[:3, :3] /= 1000
            M = L @ M; pid = par[pid]
        return M
    def top(pid):
        while par[pid]: pid = par[pid]
        return GO[pid]
    out = {}
    for o in env.objects:
        if o.type.name != 'SkinnedMeshRenderer':
            continue
        st = o.read_typetree(); gt = objs[st['m_GameObject']['m_PathID']].read_typetree()
        if not gt['m_Name'].startswith('har'):
            continue
        tp = next(c['component']['m_PathID'] for c in gt['m_Component'] if c['component']['m_PathID'] in T)
        h = MeshHandler(objs[st['m_Mesh']['m_PathID']].read()); h.process()
        V = np.c_[np.asarray(h.m_Vertices, np.float64), np.ones(len(h.m_Vertices))]
        mt = objs[st['m_Mesh']['m_PathID']].read_typetree()
        Ms = [world(b['m_PathID']) @ mat(bp) for b, bp in zip(st['m_Bones'], mt['m_BindPose'])]
        P = np.zeros((len(V), 4))
        for i, sk in enumerate(mt['m_Skin']):
            for k in range(4):
                w = sk[f'weight[{k}]']
                if w:
                    P[i] += w * (Ms[sk[f'boneIndex[{k}]']] @ V[i])
        out[(top(tp), gt['m_Name'])] = P[:, :3]
    return out


if __name__ == '__main__':
    A, B = skinned(sys.argv[1]), skinned(sys.argv[2])
    C = skinned(sys.argv[2], shrink='ATH_Head_Top')
    for k in sorted(A):
        d = np.abs(A[k] - B[k]).max()
        ext = (C[k].max(0) - C[k].min(0))
        print(k, 'max diff %.2e' % d, 'hidden extent', ext.round(3), 'normal extent', (A[k].max(0) - A[k].min(0)).round(3))
