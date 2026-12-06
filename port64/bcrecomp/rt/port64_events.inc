/* port64: BattleCoreEngineSendEvent payload translation (64-bit C# layout -> 32-bit guest layout).
 * C# marshals each EngineEvent arg struct with Marshal.StructureToPtr, so on arm64 every string /
 * IntPtr field is 8 bytes (8-aligned) while the arm32 engine reads 4-byte pointers. Struct layouts are
 * the ones in BattleCoreCL.dll (EngineEvent/*Arg). Events without pointer fields are passed as-is.
 * Included by exports_shim.c after the bounce helpers. */

#ifndef BCR_LOGE
#ifdef __ANDROID__
#include <android/log.h>
#define BCR_LOGE(...) __android_log_print(ANDROID_LOG_ERROR, "bcrecomp", __VA_ARGS__)
#else
#define BCR_LOGE(...) do { fprintf(stderr, "[bcrecomp ERROR] " __VA_ARGS__); fputc(10, stderr); } while (0)
#endif
#endif

static uint32_t ev_str(uint32_t *bcur, const uint8_t *host_field) {
    const char *s; memcpy(&s, host_field, 8);
    if (!s) return 0;
    uint32_t n = (uint32_t)strlen(s) + 1u, g = bounce_take(bcur, n);
    if (g) memcpy(bcr_arena + g, s, n);
    return g;
}

/* Returns the guest payload address (0 = pass through unchanged) and its size in *gsize.
 * For GetDebugOption the caller copies the output back with ev_post(). */
static uint32_t ev_translate(int32_t type, const uint8_t *h, uint32_t hsize, uint32_t *bcur, uint32_t *gsize) {
    uint32_t g;
    switch (type) {
    case 1: { /* SetPlayerCharacter: 13 x i32, 4 x LPStr, DeckCardInfo[9], u32[17] */
        if (hsize != 592u) { BCR_LOGE("SetPlayerCharacterArg: unexpected host size %u", hsize); return 0; }
        g = bounce_take(bcur, 496u); uint8_t *o = bcr_arena + g;
        memcpy(o, h, 52);
        for (int i = 0; i < 4; i++) { uint32_t p = ev_str(bcur, h + 56 + 8 * i); memcpy(o + 52 + 4 * i, &p, 4); }
        for (int c = 0; c < 9; c++) {
            const uint8_t *hc = h + 88 + 48 * c; uint8_t *oc = o + 68 + 40 * c;
            memcpy(oc, hc, 4);                                   /* card_id */
            uint32_t p = ev_str(bcur, hc + 8); memcpy(oc + 4, &p, 4); /* mothead_name */
            memcpy(oc + 8, hc + 16, 32);                         /* cool_time..chip_damage */
        }
        memcpy(o + 428, h + 520, 68);                            /* equip_item_list[17] */
        *gsize = 496u; return g;
    }
    case 8:      /* PlayWaza     { i32 player_no; LPStr mothead_name; } */
    case 65536: { /* PlayMothead  (same layout) */
        if (hsize != 16u) { BCR_LOGE("event %d: unexpected host size %u", type, hsize); return 0; }
        g = bounce_take(bcur, 8u); uint8_t *o = bcr_arena + g;
        memcpy(o, h, 4); uint32_t p = ev_str(bcur, h + 8); memcpy(o + 4, &p, 4);
        *gsize = 8u; return g;
    }
    case 11: { /* ApplyGameParam { IntPtr ptr; i32 length; } */
        if (hsize != 16u) { BCR_LOGE("ApplyGameParamArg: unexpected host size %u", hsize); return 0; }
        const void *buf; int32_t len; memcpy(&buf, h, 8); memcpy(&len, h + 8, 4);
        uint32_t gb = 0;
        if (buf && len > 0) { gb = bounce_take(bcur, (uint32_t)len); if (gb) memcpy(bcr_arena + gb, buf, (size_t)len); }
        g = bounce_take(bcur, 8u); memcpy(bcr_arena + g, &gb, 4); memcpy(bcr_arena + g + 4, &len, 4);
        *gsize = 8u; return g;
    }
    case 19: { /* RegisterWeaponTrace { i32 player_no, id; f32 x6; LPStr parent_bone_name; } */
        if (hsize != 40u) { BCR_LOGE("RegisterWeaponTraceData: unexpected host size %u", hsize); return 0; }
        g = bounce_take(bcur, 36u); uint8_t *o = bcr_arena + g;
        memcpy(o, h, 32); uint32_t p = ev_str(bcur, h + 32); memcpy(o + 32, &p, 4);
        *gsize = 36u; return g;
    }
    case 65537: { /* GetDebugOption { IntPtr outbuf; u32 outbuf_size; i32 outbuf_version; } (output) */
        if (hsize != 16u) { BCR_LOGE("GetDebugOptionDataArg: unexpected host size %u", hsize); return 0; }
        const void *ob; uint32_t osz; memcpy(&ob, h, 8); memcpy(&osz, h + 8, 4);
        uint32_t gb = (ob && osz) ? bounce_take(bcur, osz) : 0;
        if (gb) memcpy(bcr_arena + gb, ob, osz);
        g = bounce_take(bcur, 12u); memcpy(bcr_arena + g, &gb, 4); memcpy(bcr_arena + g + 4, h + 8, 8);
        *gsize = 12u; return g;
    }
    default:
        return 0;
    }
}

static void ev_post(int32_t type, const uint8_t *h, uint32_t g) {
    if (type != 65537 || !g) return;
    void *ob; uint32_t osz, gb; memcpy(&ob, h, 8); memcpy(&osz, h + 8, 4); memcpy(&gb, bcr_arena + g, 4);
    if (ob && gb && osz) memcpy(ob, bcr_arena + gb, osz);
}
