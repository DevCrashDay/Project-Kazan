"""Read the written bundle back with UnityPy and render Char_210 variant/LOD meshes with their textures."""
import sys, numpy as np
from PIL import Image
from tmlib import variants, UnityPy
from UnityPy.helpers.MeshHelper import MeshHandler
from render_glb import render
env = UnityPy.load(sys.argv[1]); var = variants(env)
prims = []
for part, (o, r, mesh) in var[(sys.argv[3], int(sys.argv[4]))].items():
    h = MeshHandler(mesh); h.process()
    if not h.m_Vertices: print(part, 'empty'); continue
    V = np.asarray(h.m_Vertices, float); N = np.asarray(h.m_Normals, float); UV = np.asarray(h.m_UV0, float)
    T = np.asarray(h.get_triangles()[0]); J = np.asarray(h.m_BoneIndices); W = np.asarray(h.m_BoneWeights)
    print(part, len(V), 'verts', len(T), 'tris', 'max bone', J.max(), 'bones', len(r.m_Bones), 'wsum', W.sum(1).min().round(3), W.sum(1).max().round(3))
    mat = r.m_Materials[0].read(); tex = mat.m_SavedProperties.m_TexEnvs
    main = dict(tex)['_MainTex'].m_Texture.read().image.convert('RGBA')
    img = np.asarray(main)
    # view space: x right = -unity x (front view), y up = unity z, z toward viewer = -unity y
    P = np.stack([-V[:, 0], V[:, 2], -V[:, 1]], 1); NN = np.stack([-N[:, 0], N[:, 2], -N[:, 1]], 1)
    prims.append(dict(pos=P, nrm=NN, uv=np.stack([UV[:, 0], 1 - UV[:, 1]], 1), idx=T, tex=img, wrap=(33071, 33071),
                      alpha='MASK' if part == 'trs' else 'OPAQUE', cutoff=0.5))
Image.fromarray(np.concatenate([render(prims, y) for y in (0, 90, 180)], 1)).save(sys.argv[2])
print('saved', sys.argv[2])
