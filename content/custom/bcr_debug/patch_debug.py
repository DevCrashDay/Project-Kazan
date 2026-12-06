"""Add logcat lines to a COPY of the bcrecomp sources (tag bcr-req): every resource request the engine
hands to C# (GetLoadResourceRequest) and every result C# returns (SetLoadResourceResult).
  python3 patch_debug.py <src dir>"""
import sys, os

src = sys.argv[1]
p = os.path.join(src, 'exports_shim.c')
s = open(p).read()
if 'bcr-req' not in s:
    s = '#include <android/log.h>\n' + s
    old = '    if (a1) { uint32_t gv = bcr_ld32(bcr_arena, slot_1); *a1 = gv ? (void *)(bcr_arena + gv) : NULL; }\n'
    assert s.count(old) == 1
    s = s.replace(old, old + '    if ((int32_t)r32 >= 0 && a1 && *a1) __android_log_print(ANDROID_LOG_INFO, "bcr-req", '
                  '"req=%d type=0x%x name=%s", (int32_t)r32, a0 ? *(uint32_t *)a0 : 0, (const char *)*a1);\n')
    old2 = 'BCR_EXPORT void BattleCoreExtInterface_SetLoadResourceResult(int32_t a0, int32_t a1, void *a2, uint32_t a3) {\n'
    assert s.count(old2) == 1
    s = s.replace(old2, old2 + '    __android_log_print(ANDROID_LOG_INFO, "bcr-req", "result req=%d err=%d size=%u", a0, a1, a3);\n')
    open(p, 'w').write(s)
    print('patched', p)

p = os.path.join(src, 'port64_events.inc')
s = open(p).read()
if 'bcr-equip' not in s:
    old = '        memcpy(o + 428, h + 520, 68);                            /* equip_item_list[17] */\n'
    assert s.count(old) == 1
    s = s.replace(old, old + '        { const uint32_t *q = (const uint32_t *)(h + 520); __android_log_print(4, "bcr-equip", '
                  '"SetPlayerCharacter player=%d chara=%d var=%d items=%u,%u,%u,%u,%u", *(const int32_t *)h, '
                  '*(const int32_t *)(h + 4), *(const int32_t *)(h + 8), q[0], q[1], q[2], q[3], q[4]); }\n')
    open(p, 'w').write(s)
    print('patched', p)

# probes inside the engine's item lookup (Ghidra FUN_00082154 = guest 0x72154)
PROBES = {
    'lifted_11.c': [('L_072154: ', '__android_log_print(4, "bcr-item", "enter chara=%d var=%d items=%u,%u", (int)cpu->r[1], (int)cpu->r[2], bcr_ld32(arena, cpu->r[3]), bcr_ld32(arena, cpu->r[3] + 4)); ')],
    'lifted_12.c': [('L_072684: ', '{ uint32_t _b = bcr_ld32(arena, cpu->r[4] + 0x18), _e = bcr_ld32(arena, cpu->r[4] + 0x1c); __android_log_print(4, "bcr-item", "chunk %08x state=%u recs=%u first=%u last=%u lastname=%s hdr=%08x %08x %08x %08x", cpu->r[4], bcr_ld32(arena, cpu->r[4] + 8), (_e - _b) / 120u, _b ? bcr_ld32(arena, _b) : 0, _e ? bcr_ld32(arena, _e - 120) : 0, _e ? (const char *)(arena + _e - 112) : "", bcr_ld32(arena, cpu->r[4] + 0x0c), bcr_ld32(arena, cpu->r[4] + 0x10), bcr_ld32(arena, cpu->r[4] + 0x14), bcr_ld32(arena, cpu->r[4] + 0x20)); } '),
                    ('L_072764: ', '__android_log_print(4, "bcr-item", "match rec=%08x id=%u", cpu->r[3], cpu->r[3] ? bcr_ld32(arena, cpu->r[3]) : 0); ')],
}
for fn, probes in PROBES.items():
    p = os.path.join(src, fn)
    s = open(p).read()
    if 'bcr-item' in s:
        continue
    s = '#include <android/log.h>\n' + s
    for label, stmt in probes:
        assert s.count('\n' + label) == 1, label
        s = s.replace('\n' + label, '\n' + label + stmt, 1)
    open(p, 'w').write(s)
    print('patched', p)

# bone names the engine reports to ModelTest (tag bcr-bone)
p = os.path.join(src, 'exports_shim.c')
s = open(p).read()
if 'bcr-bone' not in s:
    old = '''    uint32_t r32 = bcr_call_export_u32("BattleCorePlayerInterface_GetBoneName", gargs, 2);
    return r32 ? (void *)(bcr_arena + r32) : NULL;'''
    assert s.count(old) == 1
    s = s.replace(old, '''    uint32_t r32 = bcr_call_export_u32("BattleCorePlayerInterface_GetBoneName", gargs, 2);
    __android_log_print(ANDROID_LOG_INFO, "bcr-bone", "player=%d bone[%d]=%s", a0, a1, r32 ? (const char *)(bcr_arena + r32) : "(null)");
    return r32 ? (void *)(bcr_arena + r32) : NULL;''')
    open(p, 'w').write(s)
    print('patched bone names', p)
