import os
"""Read Tekken Mobile character prefabs (skeleton + renderers) in Unity mesh space."""
import sys
import numpy as np
sys.path.insert(0, (os.path.normpath(os.path.join(os.path.dirname(os.path.abspath(__file__)), '../..')) + r'\toolchain\pylibs'))
import UnityPy
from UnityPy.helpers.MeshHelper import MeshHandler

AB = (os.path.normpath(os.path.join(os.path.dirname(os.path.abspath(__file__)), '../..')) + r'\game\decoded\tekken\assets\tekkenoffline\ab\bnsi.character.chr')


def trs(t):
    q, p, s = t.m_LocalRotation, t.m_LocalPosition, t.m_LocalScale
    x, y, z, w = q.x, q.y, q.z, q.w
    r = np.array([[1 - 2 * (y * y + z * z), 2 * (x * y - z * w), 2 * (x * z + y * w)],
                  [2 * (x * y + z * w), 1 - 2 * (x * x + z * z), 2 * (y * z - x * w)],
                  [2 * (x * z - y * w), 2 * (y * z + x * w), 1 - 2 * (x * x + y * y)]])
    m = np.eye(4)
    m[:3, :3] = r * np.array([s.x, s.y, s.z])
    m[:3, 3] = [p.x, p.y, p.z]
    return m


def bp_mat(bp):
    return np.array([[bp[f'e{i}{j}'] for j in range(4)] for i in range(4)], np.float64)


class Char:
    """prefab Char_<cid>[_<var>]: bones {name: world 4x4 (prefab space)}, parent, bindpose
    {name: 4x4 mesh-space bindpose}, parts {(part, lod): dict(V, N, UV, F, B (bone names per
    vertex x4), W, smr_obj, mesh_obj, mat_obj)}"""

    def __init__(self, cid, var='00', env=None):
        self.cid = cid
        self.env = env or UnityPy.load(AB + cid)
        name = f'Char_{cid}' if var == '00' else f'Char_{cid}_{var}'
        root = None
        for o in self.env.objects:
            if o.type.name == 'GameObject' and o.read().m_Name == name:
                go = o.read()
                root = next(c.component.read() for c in go.m_Component if c.component.type.name == 'Transform')
        assert root is not None, name
        self.world, self.parent, self.tobj = {}, {}, {}
        self.parts = {}
        self._walk(root, np.eye(4), None)
        # exact bind matrices from the renderers; other bones from the nearest ancestor that has
        # one plus the prefab's local chain below it (prefab pose != bind pose for some rigs)
        self.bind = {}
        for (part, lod), d in self.parts.items():
            for n, bp in zip(d['bone_names'], d['BP']):
                self.bind.setdefault(n, bp)
        G = {n: np.linalg.inv(bp) for n, bp in self.bind.items()}
        for n in self.world:
            if n in G:
                continue
            a = self.parent.get(n)
            while a is not None and a not in G:
                a = self.parent.get(a)
            if a is None:            # no ancestor with a bind pose: prefab space -> mesh space via Hip
                h = 'Hip' if 'Hip' in G else next(iter(G))
                G[n] = G[h] @ np.linalg.inv(self.world[h]) @ self.world[n]
            else:
                G[n] = G[a] @ np.linalg.inv(self.world[a]) @ self.world[n]
            self.bind[n] = np.linalg.inv(G[n])
        self.G = G

    def _walk(self, t, Wp, pname):
        go = t.m_GameObject.read()
        n = go.m_Name
        W = Wp @ trs(t)
        if n not in self.world:
            self.world[n] = W
            self.parent[n] = pname
            self.tobj[n] = t
        for c in go.m_Component:
            if c.component.type.name == 'SkinnedMeshRenderer':
                self._renderer(c.component)
        for ch in t.m_Children:
            self._walk(ch.read(), W, n)

    def _renderer(self, ptr):
        smr = ptr.read()
        mobj = smr.m_Mesh.deref()
        mesh = mobj.read()
        lod = int(mesh.m_Name.split('LOD')[1])
        part = mesh.m_Name.split('_LOD')[0]
        h = MeshHandler(mesh); h.process()
        V = np.asarray(h.m_Vertices, np.float64)
        N = np.asarray(h.m_Normals, np.float64) if h.m_Normals else np.zeros_like(V)
        UV = np.asarray(h.m_UV0, np.float64) if h.m_UV0 else np.zeros((len(V), 2))
        F = np.asarray([tri for ts in h.get_triangles() for tri in ts], np.int64).reshape(-1, 3)
        J = np.asarray(h.m_BoneIndices, np.int64)[:, :4]
        Wt = np.asarray(h.m_BoneWeights, np.float64)[:, :4]
        names = [b.read().m_GameObject.read().m_Name for b in smr.m_Bones]
        mt = mobj.read_typetree()
        BP = [bp_mat(b) for b in mt['m_BindPose']]
        mat = smr.m_Materials[0].deref()
        self.parts[(part, lod)] = dict(V=V, N=N, UV=UV, F=F, J=J, W=Wt, bone_names=names, BP=BP,
                                       B=np.array(names, object)[J], smr_obj=ptr.deref(), mesh_obj=mobj,
                                       mat_obj=mat, hashes=mt['m_BoneNameHashes'])

    def bone_pos(self, n):
        """bone origin in mesh space"""
        return np.linalg.inv(self.bind[n])[:3, 3]

    def ancestors(self, n):
        out = []
        while n is not None:
            out.append(n)
            n = self.parent.get(n)
        return out


def texture(mat_obj, slot='_MainTex'):
    mt = mat_obj.read()
    for k, v in mt.m_SavedProperties.m_TexEnvs:
        if k == slot and v.m_Texture.path_id:
            t = v.m_Texture.read()
            return t.m_Name, np.asarray(t.image.convert('RGBA'))
    return None, None


def components(V, F, tol=1e-4):
    """connected components of a triangle mesh (vertices welded by position) -> label per vertex"""
    key = np.round(V / tol).astype(np.int64)
    _, inv = np.unique(key, axis=0, return_inverse=True)
    inv = inv.ravel()
    n = inv.max() + 1 if len(inv) else 0
    par = np.arange(n)

    def find(a):
        while par[a] != a:
            par[a] = par[par[a]]
            a = par[a]
        return a
    for f in inv[F]:
        r0 = find(f[0])
        for x in f[1:]:
            r = find(x)
            if r != r0:
                par[r] = r0
    roots = np.array([find(i) for i in range(n)])
    return roots[inv]
