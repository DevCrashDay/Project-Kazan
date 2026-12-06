"""Add swing-bone probes (logcat tag bcr-swing) to a COPY of the lifted bcrecomp sources.
  python3 patch_swing.py <src dir>
Guest addresses = ELF VA of the original armeabi-v7a lib (Ghidra address - 0x10000).
  0x083790  player per-frame update (r0=player, r1=float dt)
  0x0221fc  swing model: set step on model+0x80 and every node+0x450 (r0=player model holder, r1=float)
  0x0e3770  swing model tick (vtable slot 6; r0=swing model, r1=bone matrix array, 0x40 per bone)
  0x0e7484  swing node update (r0=node, 0x460 bytes; gate: node+0x274==1 || node+0x4d) && !node+0x4c)
"""
import sys, os

src = sys.argv[1]
HDR = r'''#include <android/log.h>
#include <stdio.h>
#include <string.h>
#ifndef BCR_SWING_PROBE
#define BCR_SWING_PROBE
static inline float swp_f(const uint8_t *a, uint32_t p) { uint32_t v = bcr_ld32(a, p); float f; memcpy(&f, &v, 4); return f; }
static inline float swp_rf(uint32_t v) { float f; memcpy(&f, &v, 4); return f; }
extern volatile uint32_t swp_node_calls, swp_node_pass;
int swp_ko(void);
extern volatile uint32_t swp_mat[8], swp_model[8];
#endif
'''

def L(cnt, every, body):
    return '{ static uint32_t _c; if ((_c++ %% %d) == 0) { %s } } ' % (every, body) if cnt else body

PROBES = {
    'lifted_05.c': [('L_01c5bc: ', '{ static uint32_t _mc; if ((_mc++ % 7) == 0) { uint32_t a2 = cpu->r[2]; __android_log_print(4, "bcr-swing", "setmot h=%08x r1=%08x name=%.40s track=%d", cpu->r[0], cpu->r[1], (a2 > 0x40000000u && a2 < 0xf0000000u) ? (const char *)(arena + a2) : "?", (int)cpu->r[3]); } } ')],
    'lifted_06.c': [('L_01d074: ', '{ uint32_t _h = cpu->r[0]; if ((swp_ko() & 64) && bcr_ld32(arena, _h + 0x34) && bcr_ld32(arena, _h + 0x2c) && bcr_ld32(arena, _h + 0x74)) { uint32_t _n = bcr_ld32(arena, bcr_ld32(arena, bcr_ld32(arena, _h + 0x2c)) + 0x18), _j; for (_j = 0; _j < _n; _j++) bcr_st32(arena, bcr_ld32(arena, _h + 0x74) + _j * 4, 0); } } '),
                    ('L_01d074: ', '{ static uint32_t _gc; uint32_t h = cpu->r[0]; if (bcr_ld32(arena, h + 0x30) && bcr_ld32(arena, h + 0x2c) && bcr_ld32(arena, bcr_ld32(arena, bcr_ld32(arena, h + 0x2c)) + 0x18) && (_gc++ % 240) == 0) { '
        'int nt = (int)bcr_ld32(arena, h + 0x24); uint32_t mo = bcr_ld32(arena, h + 0x30), p4 = bcr_ld32(arena, mo + 4), p8 = bcr_ld32(arena, mo + 8); '
        'uint32_t sb = bcr_ld32(arena, bcr_ld32(arena, h + 0x2c)), nsb = bcr_ld32(arena, sb + 0x18), base = bcr_ld32(arena, sb + 0xc) + bcr_ld32(arena, sb + 0x10) + bcr_ld32(arena, sb + 0x14); '
        'uint32_t t70 = bcr_ld32(arena, h + 0x70), t74 = bcr_ld32(arena, h + 0x74), j; int i; char b[600]; int o = 0; '
        '{ uint32_t hd = h + 0x3c, it = bcr_ld32(arena, hd); int cntl = 0; while (it && it != hd && cntl < 1000) { cntl++; it = bcr_ld32(arena, it); } o += snprintf(b + o, sizeof b - o, "sbi_list=%d ", cntl); } o += snprintf(b + o, sizeof b - o, "h=%08x tracks=%d nsb=%u base=%u f7c=%u f80=%g t74:", h, nt, nsb, base, bcr_ld32(arena, h + 0x7c), (double)swp_f(arena, h + 0x80)); '
        'for (j = 0; j < nsb && j < 24 && t74; j++) o += snprintf(b + o, sizeof b - o, "%u", bcr_ld32(arena, t74 + j * 4) != 0); '
        'for (i = 0; i < nt && i < 6 && o < 500; i++) { uint32_t a = bcr_ld32(arena, p4 + 0x54 + i * 0x90), e = bcr_ld32(arena, p4 + 0x58 + i * 0x90), ti = t70 ? bcr_ld32(arena, t70 + i * 4) : 0; '
        'o += snprintf(b + o, sizeof b - o, " | tr%d act=%d rng=%u..%u t70:", i, a != e, bcr_ld32(arena, p8 + 0x38 + i * 0x90), bcr_ld32(arena, p8 + 0x3c + i * 0x90)); '
        'for (j = 0; j < nsb && j < 24 && ti; j++) o += snprintf(b + o, sizeof b - o, "%u", bcr_ld32(arena, ti + j * 4) != 0); } '
        '__android_log_print(4, "bcr-swing", "gate %s", b); } } ')],
    'lifted_04.c': [('L_083790: ', L(1, 240,
        '__android_log_print(4, "bcr-swing", "player_update p=%08x dt=%g", cpu->r[0], (double)swp_rf(cpu->r[1]));'))],
    'lifted_14.c': [('L_0221fc: ', L(1, 240,
        '__android_log_print(4, "bcr-swing", "set_step holder=%08x step=%g", cpu->r[0], (double)swp_rf(cpu->r[1]));'))],
    'lifted_11.c': [('L_0e3770: ', L(1, 120,
        'uint32_t m = cpu->r[0], n = bcr_ld32(arena, m + 0x4c), mt = cpu->r[1]; '
        'uint32_t bi = n ? bcr_ld32(arena, n + 0xc) : 0; '
        '__android_log_print(4, "bcr-swing", "tick m=%08x skel=%08x groups=%u nodes=%u step=%g f37=%u f60=%u f84=%u f85=%u node0=%08x valid=%u bone=%u b4c=%u b4d=%u s274=%u n450=%g pos=%g,%g,%g mat=%g,%g,%g calls=%u pass=%u", '
        'm, bcr_ld32(arena, m + 0x30), bcr_ld32(arena, m + 0x40), bcr_ld32(arena, m + 0x48), (double)swp_f(arena, m + 0x80), '
        'bcr_ld8(arena, m + 0x37), bcr_ld8(arena, m + 0x60), bcr_ld8(arena, m + 0x84), bcr_ld8(arena, m + 0x85), n, '
        'n ? bcr_ld8(arena, n + 4) : 0, bi, n ? bcr_ld8(arena, n + 0x4c) : 0, n ? bcr_ld8(arena, n + 0x4d) : 0, n ? bcr_ld32(arena, n + 0x274) : 0, '
        'n ? (double)swp_f(arena, n + 0x450) : 0.0, n ? (double)swp_f(arena, n + 0x50) : 0.0, n ? (double)swp_f(arena, n + 0x54) : 0.0, n ? (double)swp_f(arena, n + 0x58) : 0.0, '
        '(n && mt) ? (double)swp_f(arena, mt + bi * 0x40 + 0x30) : 0.0, (n && mt) ? (double)swp_f(arena, mt + bi * 0x40 + 0x34) : 0.0, (n && mt) ? (double)swp_f(arena, mt + bi * 0x40 + 0x38) : 0.0, '
        'swp_node_calls, swp_node_pass);')),
        ('L_0e3770: ', '{ uint32_t _fm = cpu->r[0], _fn = bcr_ld32(arena, _fm + 0x48), _fb = bcr_ld32(arena, _fm + 0x4c), _fi; int _kv = swp_ko(); if (_kv & 48) for (_fi = 0; _fi < _fn; _fi++) { float _one = (_kv & 16) ? 1.0f : 0.5f; uint32_t _u; memcpy(&_u, &_one, 4); bcr_st32(arena, _fb + _fi * 0x460 + 0x3c4, _u); } } '),
        ('L_0e3770: ', '{ uint32_t _m = cpu->r[0], _k, _f = 8; for (_k = 0; _k < 8; _k++) if (swp_model[_k] == _m) _f = _k; if (_f == 8) { for (_k = 0; _k < 7; _k++) { swp_model[_k] = swp_model[_k+1]; swp_mat[_k] = swp_mat[_k+1]; } _f = 7; swp_model[7] = _m; } swp_mat[_f] = cpu->r[1]; } '),
        ('L_0e3770: ', '{ static uint32_t _vc; uint32_t _m = cpu->r[0]; if (bcr_ld32(arena, _m + 0x48) > 3 && (_vc++ % 20) == 0) { uint32_t q = bcr_ld32(arena, _m + 0x4c) + 3 * 0x460; '
         '{ uint32_t _nn = bcr_ld32(arena, _m + 0x48), _b0 = bcr_ld32(arena, _m + 0x4c), _i; char _w[400]; int _o = 0; for (_i = 0; _i < _nn && _i < 40 && _o < 380; _i++) _o += snprintf(_w + _o, sizeof _w - _o, "%.2f/%u ", (double)swp_f(arena, _b0 + _i * 0x460 + 0x3c4), bcr_ld8(arena, _b0 + _i * 0x460 + 0x3c0)); __android_log_print(4, "bcr-swing", "w3c4/b3c0 m=%08x: %s", _m, _w); } '
         '__android_log_print(4, "bcr-swing", "vel m=%08x n3 pos=%.4f,%.4f,%.4f prev=%.4f,%.4f,%.4f vel=%.5f,%.5f,%.5f f440=%.4f,%.4f,%.4f step=%g", _m, '
         '(double)swp_f(arena, q + 0x50), (double)swp_f(arena, q + 0x54), (double)swp_f(arena, q + 0x58), (double)swp_f(arena, q + 0x60), (double)swp_f(arena, q + 0x64), (double)swp_f(arena, q + 0x68), '
         '(double)swp_f(arena, q + 0x70), (double)swp_f(arena, q + 0x74), (double)swp_f(arena, q + 0x78), (double)swp_f(arena, q + 0x440), (double)swp_f(arena, q + 0x444), (double)swp_f(arena, q + 0x448), (double)swp_f(arena, q + 0x450)); } } '),
        ('L_0e3770: ', '{ static uint32_t _seen[8]; uint32_t _m = cpu->r[0], _k, _new = 1; for (_k = 0; _k < 8; _k++) if (_seen[_k] == _m) _new = 0; '
         'if (_new) { for (_k = 0; _k < 7; _k++) _seen[_k] = _seen[_k + 1]; _seen[7] = _m; '
         'uint32_t _nn = bcr_ld32(arena, _m + 0x48), _b = bcr_ld32(arena, _m + 0x4c); '
         'for (_k = 0; _k < _nn && _k < 48; _k++) { uint32_t q = _b + _k * 0x460; '
         '__android_log_print(4, "bcr-swing", "node m=%08x #%u valid=%u grp=%d bone=%d bone10=%d parent=%08x f1c=%g t20=%d t24=%d f28=%g f2c=%g f30=%g f34=%g b38=%u fd0=%g fd4=%g fd8=%g fdc=%g n230=%u lim3c=%g,%g,%g,%g e0=%g f4=%g", '
         '_m, _k, bcr_ld8(arena, q + 4), (int)bcr_ld32(arena, q + 8), (int)bcr_ld32(arena, q + 0xc), (int)bcr_ld32(arena, q + 0x10), bcr_ld32(arena, q + 0x14), '
         '(double)swp_f(arena, q + 0x1c), (int)bcr_ld32(arena, q + 0x20), (int)bcr_ld32(arena, q + 0x24), (double)swp_f(arena, q + 0x28), (double)swp_f(arena, q + 0x2c), '
         '(double)swp_f(arena, q + 0x30), (double)swp_f(arena, q + 0x34), bcr_ld8(arena, q + 0x38), (double)swp_f(arena, q + 0xd0), (double)swp_f(arena, q + 0xd4), '
         '(double)swp_f(arena, q + 0xd8), (double)swp_f(arena, q + 0xdc), bcr_ld32(arena, q + 0x230), (double)swp_f(arena, q + 0x3c), (double)swp_f(arena, q + 0x40), (double)swp_f(arena, q + 0x44), (double)swp_f(arena, q + 0x48), (double)swp_f(arena, q + 0xe0), (double)swp_f(arena, q + 0xf4)); } } } ')],
    'lifted_00.c': [('L_0e7484: ',
        '{ uint32_t _n = cpu->r[0]; swp_node_calls++; if ((bcr_ld32(arena, _n + 0x274) == 1 || bcr_ld8(arena, _n + 0x4d)) && !bcr_ld8(arena, _n + 0x4c)) swp_node_pass++; } ')],
}


SHIM_HELPER = r"""
#include <math.h>
volatile uint32_t swp_mat[8], swp_model[8];
/* swing rigidity probe: per swing bone, the smallest (over body bones j) max change of its rotation
   relative to j within a 2 s window. ~0 deg = moves rigidly with some body bone. */
static void swp_qrel(const float *a, const float *b, float *o) { /* o = conj(a) * b */
  float x1 = -a[0], y1 = -a[1], z1 = -a[2], w1 = a[3], x2 = b[0], y2 = b[1], z2 = b[2], w2 = b[3];
  o[0] = w1*x2 + x1*w2 + y1*z2 - z1*y2; o[1] = w1*y2 - x1*z2 + y1*w2 + z1*x2;
  o[2] = w1*z2 + x1*y2 - y1*x2 + z1*w2; o[3] = w1*w2 - x1*x2 - y1*y2 - z1*z2; }
static float swp_ang(const float *a, const float *b) { float d = fabsf(a[0]*b[0]+a[1]*b[1]+a[2]*b[2]+a[3]*b[3]); if (d > 1) d = 1; return 2 * acosf(d) * 57.2958f; }
#define SWP_MAXB 200
#define SWP_MAXS 40
static void swp_xform(int pl, const float *t, int n) {
  static int nb[2] = {-1, -1}, ns[2], sw[2][SWP_MAXS]; static char nm[2][SWP_MAXS][40];
  static float ref[2][SWP_MAXS][SWP_MAXB][4], dev[2][SWP_MAXS][SWP_MAXB], absdev[2][SWP_MAXS]; static float absref[2][SWP_MAXS][4];
  static int cnt[2];
  if (n <= 0 || n > SWP_MAXB) return;
  if (nb[pl] != n) { nb[pl] = n; ns[pl] = 0; cnt[pl] = 0;
    for (int b = 0; b < n && ns[pl] < SWP_MAXS; b++) { uint32_t ga[2] = { (uint32_t)pl, (uint32_t)b };
      uint32_t p = bcr_call_export_u32("BattleCorePlayerInterface_GetBoneName", ga, 2); const char *s = p ? (const char *)(bcr_arena + p) : "";
      size_t L = strlen(s); if (L > 7 && strcmp(s + L - 7, "__swing") == 0) { sw[pl][ns[pl]] = b; snprintf(nm[pl][ns[pl]], 40, "%s", s); ns[pl]++; } }
    __android_log_print(4, "bcr-swing", "rig p%d bones=%d swing=%d", pl, n, ns[pl]); }
  int first = (cnt[pl] % 120) == 0;
  for (int i = 0; i < ns[pl]; i++) { int c = sw[pl][i]; const float *qc = t + c*12 + 4;
    if (first) { memcpy(absref[pl][i], qc, 16); absdev[pl][i] = 0; }
    else { float d = swp_ang(absref[pl][i], qc); if (d > absdev[pl][i]) absdev[pl][i] = d; }
    for (int j = 0; j < n; j++) { float r[4]; swp_qrel(t + j*12 + 4, qc, r);
      if (first) { memcpy(ref[pl][i][j], r, 16); dev[pl][i][j] = 0; }
      else { float d = swp_ang(ref[pl][i][j], r); if (d > dev[pl][i][j]) dev[pl][i][j] = d; } } }
  if ((cnt[pl] % 120) == 60 && ns[pl] > 0) { extern volatile uint32_t swp_mat[8];
    for (int k = 0; k < 8; k++) { if (!swp_mat[k]) continue; const float *M = (const float *)(bcr_arena + swp_mat[k]);
      float worst = 0, body = 0; int c0 = sw[pl][0];
      for (int i = 0; i < ns[pl]; i++) { int c = sw[pl][i]; float dx = M[c*16+12] - t[c*12], dy = M[c*16+13] - t[c*12+1], dz = M[c*16+14] - t[c*12+2]; float d = sqrtf(dx*dx+dy*dy+dz*dz); if (d > worst) worst = d; }
      { int c = 6; float dx = M[c*16+12] - t[c*12], dy = M[c*16+13] - t[c*12+1], dz = M[c*16+14] - t[c*12+2]; body = sqrtf(dx*dx+dy*dy+dz*dz); }
      __android_log_print(4, "bcr-swing", "cmp p%d mat#%d %08x: body bone6 |mat-xform|=%.4f  swing max |mat-xform|=%.4f  (bone %d mat=%.3f,%.3f,%.3f xform=%.3f,%.3f,%.3f)", pl, k, swp_mat[k], body, worst,
        c0, M[c0*16+12], M[c0*16+13], M[c0*16+14], t[c0*12], t[c0*12+1], t[c0*12+2]); } }
  cnt[pl]++;
  if ((cnt[pl] % 120) == 119) {
    char line[900]; int o = 0;
    for (int i = 0; i < ns[pl] && o < 800; i++) { int c = sw[pl][i]; float best = 1e9; int bj = -1;
      for (int j = 0; j < n; j++) { int isw = 0; for (int k = 0; k < ns[pl]; k++) if (sw[pl][k] == j) isw = 1;
        if (j == c || isw) continue; if (dev[pl][i][j] < best) { best = dev[pl][i][j]; bj = j; } }
      o += snprintf(line + o, sizeof line - o, " %s:%.2f/%.1f@%d", nm[pl][i] + 4, best, absdev[pl][i], bj); }
    __android_log_print(4, "bcr-swing", "rig p%d swing-vs-body(deg) min-rel/abs:%s", pl, line); }
}
"""

# what C# actually reads: GetCharacterTransform (48-byte pos/rot/scale per bone), bone 134 = first swing node bone on Kazuya
p = os.path.join(src, 'exports_shim.c')
s = open(p).read()
if 'bcr-swing' not in s:
    old = '''    uint32_t r32 = bcr_call_export_u32("BattleCorePlayerInterface_GetCharacterTransform", gargs, 2);
    if (!in_ar_1 && a1) memcpy(a1, bcr_arena + gp_1, 4);
'''
    assert s.count(old) == 1
    s = '#include <android/log.h>\n' + s
    rq = '    uint32_t r32 = bcr_call_export_u32("BattleCoreExtInterface_GetLoadResourceRequest", gargs, 3);\n'
    assert s.count(rq) == 1
    s = s.replace(rq, rq + '    if ((int32_t)r32 >= 0 && gp_0) { uint32_t ty = bcr_ld32(bcr_arena, gp_0); uint32_t nm = bcr_ld32(bcr_arena, slot_1); if ((ty >> 8) == 0x534249u || (ty >> 16) == 0x5342u) __android_log_print(4, "bcr-swing", "req %d type=%08x name=%s", (int)r32, ty, nm ? (const char *)(bcr_arena + nm) : "?"); }\n', 1)
    hdr = 'BCR_EXPORT void * BattleCorePlayerInterface_GetCharacterTransform'
    assert s.count(hdr) == 1
    s = s.replace(hdr, SHIM_HELPER + hdr, 1)
    s = s.replace(old, old + '''    if (r32 && a1 && a0 >= 0 && a0 < 2) swp_xform(a0, (const float *)(bcr_arena + r32), *(int32_t *)a1);
''')
    open(p, 'w').write(s)
    print('patched', p)


# knock-out switches for the node sub-passes (bitmask in /sdcard/Android/data/eu.bandainamcoent.tekkenmobile/files/swing_ko, re-read ~1/s):
#   1 = skip 0xe7714 (collision 1), 2 = skip 0xe79ec (collision 2), 4 = skip 0xe8a60 (angle limit), 8 = skip 0xe8f70 (final)
KO_HDR = r"""
#include <stdio.h>
int swp_ko(void) { static int v, c; if ((c++ % 2000) == 0) { FILE *f = fopen("/sdcard/Android/data/eu.bandainamcoent.tekkenmobile/files/swing_ko", "r"); v = 0; if (f) { if (fscanf(f, "%d", &v) != 1) v = 0; fclose(f); } { static int last = -99, lf = -99; int ok = f != 0; if (v != last || ok != lf) { __android_log_print(4, "bcr-swing", "ko=%d file=%s", v, ok ? "ok" : "unreadable"); last = v; lf = ok; } } } return v; }
"""
KO = [('L_0e7598: { cpu->r[14] = 0x400e759du; return 0x400e7715u; }', 1, 'L_0e759c'),
      ('L_0e75a0: { cpu->r[14] = 0x400e75a5u; return 0x400e79edu; }', 2, 'L_0e75a4'),
      ('L_0e75a8: { cpu->r[14] = 0x400e75adu; return 0x400e8a61u; }', 4, 'L_0e75ac'),
      ('L_0e75b0: { cpu->r[14] = 0x400e75b5u; return 0x400e8f71u; }', 8, 'L_0e75b4')]

for fn, probes in PROBES.items():
    p = os.path.join(src, fn)
    s = open(p).read()
    if 'bcr-swing' in s or 'swp_node_calls' in s:
        continue
    hdr = HDR
    if fn == 'lifted_00.c':
        hdr += 'volatile uint32_t swp_node_calls, swp_node_pass;\n'
    first_nl = s.index('\n') + 1          # keep '#include "bcrecomp_rt.h"' first
    s = s[:first_nl] + hdr + s[first_nl:]
    if fn == 'lifted_00.c':
        s = s.replace(hdr, hdr + KO_HDR, 1)
        for old, bit, nxt in KO:
            assert s.count(old) == 1, old
            lab = old.split(':')[0]
            s = s.replace(old, lab + ': if (swp_ko() & %d) { goto %s; } ' % (bit, nxt) + old[len(lab) + 2:], 1)
    for label, stmt in probes:
        assert s.count('\n' + label) == 1, (fn, label)
        s = s.replace('\n' + label, '\n' + label + stmt, 1)
    open(p, 'w').write(s)
    print('patched', p)
