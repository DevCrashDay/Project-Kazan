"""Shared helpers: read Tekken Mobile character variants and the T5DR GLB."""
import sys, os
import numpy as np
sys.path.insert(0, (os.path.normpath(os.path.join(os.path.dirname(os.path.abspath(__file__)), '../..')) + r'\toolchain\pylibs'))
sys.path.insert(0, (os.path.normpath(os.path.join(os.path.dirname(os.path.abspath(__file__)), '../..')) + r'\toolchain\t5dr-scripts'))
import UnityPy
from UnityPy.helpers.MeshHelper import MeshHandler

PARTS = ('skn', 'cos', 'har1', 'har2', 'trs')


def variants(env):
    """{(variant '00'..'03', lod 0/1): {part: (smr_obj, smr, mesh_obj, mesh)}} keyed by the material id"""
    out = {}
    for o in env.objects:
        if o.type.name != 'SkinnedMeshRenderer':
            continue
        r = o.read()
        mesh_obj = r.m_Mesh.deref() if hasattr(r.m_Mesh, 'deref') else None
        mesh = r.m_Mesh.read()
        mat = r.m_Materials[0].read().m_Name           # M_CH_210_<var>_<part>
        var, part = mat.split('_')[3], mat.split('_')[4]
        lod = int(mesh.m_Name.split('LOD')[1])
        out.setdefault((var, lod), {})[part] = (o, r, mesh)
    return out


def mesh_arrays(mesh):
    h = MeshHandler(mesh)
    h.process()
    V = np.asarray(h.m_Vertices, np.float64)
    J = np.asarray(h.m_BoneIndices, np.int64)
    W = np.asarray(h.m_BoneWeights, np.float64)
    return V, J, W


def t5_mesh(path):
    from render_glb import load
    prims = load(path)
    return prims
