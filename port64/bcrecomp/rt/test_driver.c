#define _GNU_SOURCE
#include "bcrecomp_rt.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

/* Declare native 64-bit exports from exports_shim.c */
extern void     BattleCoreEngineCreate(void);
extern void     BattleCoreEngineDelete(void);
extern int32_t  BattleCoreEngineIsExist(void);
extern int32_t  BattleCoreEngineIsSequenceEnd(void);
extern int32_t  BattleCoreEngineGetMyPlayerNo(void);
extern float    BattleCoreEngineGetTickTime(void);
extern uint64_t BattleCoreEngineGetUsedMemorySize(void);
extern void     BattleCoreEngineSetResolution(int32_t w, int32_t h);
extern void     BattleCoreEngineSetFrameRate(float fps);
extern void     BattleCoreEngineSetGameMode(int32_t mode);
extern void     BattleCoreEngineSendEvent(int32_t type, void *data, uint32_t size);
extern int32_t  BattleCoreEngineTick(float dt, int32_t flag);
extern void     BattleCoreEngineGetCameraInfo(void *vec, void *quat, void *fov);
extern void    *BattleCoreEngineLockSharedMemory(int32_t idx);
extern void     BattleCoreEngineUnlockSharedMemory(int32_t idx);
extern int32_t  BattleCoreExtInterface_GetLoadResourceRequest(void *id_out, void **path_out, void *type_out);
extern float    BattleCoreGameInfoInterface_getGameSpeed(void);
extern void     BattleCoreGameInfoInterface_setGameSpeed(float spd);
extern float    BattleCoreGameInfoInterface_getBattleTime(void);
extern int32_t  BattleCoreGameInfoInterface_getRoundNo(void);
extern int32_t  BattleCoreGameInfoInterface_getWinnerPlayerNo(void);
extern void     BattleCoreGameInfoInterface_getGamePlayLog(void *log_out);
extern int32_t  BattleCorePlayerInterface_GetPlayerInfo(int32_t pno, void *info_out);
extern float    BattleCorePlayerInterface_GetPlayerDistanceLimit(int32_t pno);

static uint64_t fnv1a_64(const uint8_t *buf, size_t len) {
    uint64_t h = 14695981039346656037ULL;
    for (size_t i = 0; i < len; i++) {
        h ^= (uint64_t)buf[i];
        h *= 1099511628211ULL;
    }
    return h;
}

static uint32_t f2u(float f) {
    uint32_t u;
    memcpy(&u, &f, 4);
    return u;
}

static double now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec * 1000.0 + (double)ts.tv_nsec / 1e6;
}

int main(int argc, char **argv) {
    const char *json_path = NULL;
    int num_ticks = 120;
    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--json") == 0 && i + 1 < argc) json_path = argv[++i];
        else if (strcmp(argv[i], "--ticks") == 0 && i + 1 < argc) num_ticks = atoi(argv[++i]);
    }

    setenv("BCR_NO_AUTO_INIT", "1", 1);
    double t0 = now_ms();
    if (bcr_init(NULL) != 0) {
        fprintf(stderr, "bcr_init failed\n");
        return 1;
    }
    bcr_run_constructors();
    double t_ctors = now_ms() - t0;

    int32_t exist_before = BattleCoreEngineIsExist();

    double t1 = now_ms();
    BattleCoreEngineCreate();
    double t_create = now_ms() - t1;

    int32_t  exist_after = BattleCoreEngineIsExist();
    uint64_t mem_after   = BattleCoreEngineGetUsedMemorySize();
    int32_t  my_pno      = BattleCoreEngineGetMyPlayerNo();
    float    tick_t0     = BattleCoreEngineGetTickTime();

    BattleCoreEngineSetResolution(720, 1280);
    BattleCoreEngineSetFrameRate(60.0f);

    /* Test float setter + getter round-trip */
    BattleCoreGameInfoInterface_setGameSpeed(0.75f);
    float game_spd_custom = BattleCoreGameInfoInterface_getGameSpeed();
    BattleCoreGameInfoInterface_setGameSpeed(1.0f);
    float game_spd0 = BattleCoreGameInfoInterface_getGameSpeed();

    /* Match event sequence matching port64/re/arm32lab/start_match.py */
    BattleCoreEngineSetGameMode(0); /* GAMEMODE_SINGLE */

    int32_t game_env[4] = { 0, 99, 0, 0 };
    BattleCoreEngineSendEvent(6, game_env, sizeof(game_env));

    int32_t stage_arg[2] = { 0, 0 };
    BattleCoreEngineSendEvent(7, stage_arg, sizeof(stage_arg));

    int32_t p0[19]; memset(p0, 0, sizeof(p0));
    p0[0] = 0; p0[1] = 0; p0[8] = 1000; p0[9] = 1000;
    BattleCoreEngineSendEvent(1, p0, sizeof(p0));

    int32_t p1[19]; memset(p1, 0, sizeof(p1));
    p1[0] = 1; p1[1] = 1; p1[8] = 1000; p1[9] = 1000;
    BattleCoreEngineSendEvent(1, p1, sizeof(p1));

    BattleCoreEngineSendEvent(4, NULL, 0); /* EV_GO_NEXT_ROUND */

    int32_t seq_end_0 = BattleCoreEngineIsSequenceEnd();

    /* Run num_ticks frames and measure native execution time */
    double t_ticks_start = now_ms();
    int32_t first_tick_rc = 0, last_tick_rc = 0;
    for (int i = 0; i < num_ticks; i++) {
        int32_t rc = BattleCoreEngineTick(1.0f / 60.0f, 0);
        if (i == 0) first_tick_rc = rc;
        last_tick_rc = rc;
    }
    double t_ticks_ms = now_ms() - t_ticks_start;

    float cam_pos[4] = {0}, cam_rot[4] = {0}, cam_fov = 0.0f;
    BattleCoreEngineGetCameraInfo(cam_pos, cam_rot, &cam_fov);

    float   battle_time = BattleCoreGameInfoInterface_getBattleTime();
    int32_t round_no    = BattleCoreGameInfoInterface_getRoundNo();
    int32_t winner_pno  = BattleCoreGameInfoInterface_getWinnerPlayerNo();
    float   dist_lim0   = BattleCorePlayerInterface_GetPlayerDistanceLimit(0);

    uint8_t gameplay_log[28];
    memset(gameplay_log, 0xAA, sizeof(gameplay_log));
    BattleCoreGameInfoInterface_getGamePlayLog(gameplay_log);
    uint64_t gplog_hash = fnv1a_64(gameplay_log, sizeof(gameplay_log));

    uint8_t pinfo0[256];
    memset(pinfo0, 0x55, sizeof(pinfo0));
    int32_t pinfo0_rc = BattleCorePlayerInterface_GetPlayerInfo(0, pinfo0);
    uint64_t pinfo0_hash = fnv1a_64(pinfo0, sizeof(pinfo0));

    int32_t req_id = -99, req_type = -99;
    void *req_path = NULL;
    int32_t req_rc = BattleCoreExtInterface_GetLoadResourceRequest(&req_id, &req_path, &req_type);

    void *shm0 = BattleCoreEngineLockSharedMemory(0);
    uint64_t shm0_gaddr = shm0 ? (uint64_t)((uint8_t *)shm0 - bcr_arena) : 0ULL;
    if (shm0) BattleCoreEngineUnlockSharedMemory(0);

    uint64_t rodata_hash = fnv1a_64(bcr_arena + BCR_LOAD_BASE + 0x150800u, 0x8000u);

    /* Snapshot Engine pointer & Engine::Impl bytes before Delete */
    uint32_t eng_get_inst = bcr_export_addr("_ZN10BattleCore6Engine11getInstanceEv");
    uint32_t eng_ptr = eng_get_inst ? bcr_call_rva_u32(eng_get_inst, NULL, 0) : 0u;
    uint32_t impl_ptr = eng_ptr ? bcr_ld32(bcr_arena, eng_ptr) : 0u;
    uint8_t  impl_head[128];
    memset(impl_head, 0, sizeof(impl_head));
    if (impl_ptr) memcpy(impl_head, bcr_arena + impl_ptr, sizeof(impl_head));

    /* Cleanly delete engine (signals & joins worker pthreads!) */
    double t_del_start = now_ms();
    BattleCoreEngineDelete();
    double t_del_ms = now_ms() - t_del_start;
    int32_t exist_deleted = BattleCoreEngineIsExist();

    printf("=== bcrecomp Native 64-bit Execution Summary ===\n");
    printf("  Constructors (23)      : %.2f ms\n", t_ctors);
    printf("  IsExist (before)       : %d\n", exist_before);
    printf("  EngineCreate + threads : %.2f ms (eng=0x%08x impl=0x%08x)\n", t_create, eng_ptr, impl_ptr);
    printf("  IsExist (after)        : %d\n", exist_after);
    printf("  GetUsedMemorySize      : %llu\n", (unsigned long long)mem_after);
    printf("  GetMyPlayerNo          : %d\n", my_pno);
    printf("  GetTickTime            : %.6f (0x%08x)\n", tick_t0, f2u(tick_t0));
    printf("  GameSpeed (0.75 / 1.0) : %.3f (0x%08x) / %.3f (0x%08x)\n",
           game_spd_custom, f2u(game_spd_custom), game_spd0, f2u(game_spd0));
    printf("  Tick x %d              : %.3f ms total (%.2f us/tick = %.0f FPS!)\n",
           num_ticks, t_ticks_ms, (t_ticks_ms * 1000.0) / num_ticks,
           (num_ticks * 1000.0) / (t_ticks_ms > 0.0001 ? t_ticks_ms : 0.0001));
    printf("  Tick rc (first/last)   : %d / %d\n", first_tick_rc, last_tick_rc);
    printf("  BattleTime / Round / W : %.3f / %d / %d (distLim=%.3f)\n",
           battle_time, round_no, winner_pno, dist_lim0);
    printf("  Camera FOV             : %.4f (0x%08x) rot=[%.3f,%.3f,%.3f,%.3f]\n",
           cam_fov, f2u(cam_fov), cam_rot[0], cam_rot[1], cam_rot[2], cam_rot[3]);
    printf("  GetLoadResourceRequest : rc=%d id=%d\n", req_rc, req_id);
    printf("  LockSharedMemory(0)    : guest=0x%08llx\n", (unsigned long long)shm0_gaddr);
    printf("  EngineDelete (join 2T) : %.2f ms -> IsExist=%d\n", t_del_ms, exist_deleted);

    if (json_path) {
        FILE *jf = fopen(json_path, "w");
        if (jf) {
            fprintf(jf, "{\n");
            fprintf(jf, "  \"exist_before\": %d,\n", exist_before);
            fprintf(jf, "  \"exist_after\": %d,\n", exist_after);
            fprintf(jf, "  \"mem_after\": %llu,\n", (unsigned long long)mem_after);
            fprintf(jf, "  \"my_pno\": %d,\n", my_pno);
            fprintf(jf, "  \"tick_t0_bits\": %u,\n", f2u(tick_t0));
            fprintf(jf, "  \"seq_end_0\": %d,\n", seq_end_0);
            fprintf(jf, "  \"game_spd_custom_bits\": %u,\n", f2u(game_spd_custom));
            fprintf(jf, "  \"game_spd0_bits\": %u,\n", f2u(game_spd0));
            fprintf(jf, "  \"first_tick_rc\": %d,\n", first_tick_rc);
            fprintf(jf, "  \"last_tick_rc\": %d,\n", last_tick_rc);
            fprintf(jf, "  \"battle_time_bits\": %u,\n", f2u(battle_time));
            fprintf(jf, "  \"round_no\": %d,\n", round_no);
            fprintf(jf, "  \"winner_pno\": %d,\n", winner_pno);
            fprintf(jf, "  \"dist_lim0_bits\": %u,\n", f2u(dist_lim0));
            fprintf(jf, "  \"gplog_hash\": %llu,\n", (unsigned long long)gplog_hash);
            fprintf(jf, "  \"pinfo0_rc\": %d,\n", pinfo0_rc);
            fprintf(jf, "  \"pinfo0_hash\": %llu,\n", (unsigned long long)pinfo0_hash);
            fprintf(jf, "  \"cam_pos_bits\": [%u, %u, %u, %u],\n", f2u(cam_pos[0]), f2u(cam_pos[1]), f2u(cam_pos[2]), f2u(cam_pos[3]));
            fprintf(jf, "  \"cam_rot_bits\": [%u, %u, %u, %u],\n", f2u(cam_rot[0]), f2u(cam_rot[1]), f2u(cam_rot[2]), f2u(cam_rot[3]));
            fprintf(jf, "  \"cam_fov_bits\": %u,\n", f2u(cam_fov));
            fprintf(jf, "  \"req_rc\": %d,\n", req_rc);
            fprintf(jf, "  \"shm0_present\": %d,\n", shm0 != NULL ? 1 : 0);
            fprintf(jf, "  \"eng_ptr\": %u,\n", eng_ptr);
            fprintf(jf, "  \"impl_ptr\": %u,\n", impl_ptr);
            fprintf(jf, "  \"impl_head_hex\": \"");
            for (int i = 0; i < 128; i++) fprintf(jf, "%02x", impl_head[i]);
            fprintf(jf, "\",\n");
            fprintf(jf, "  \"rodata_hash\": %llu,\n", (unsigned long long)rodata_hash);
            fprintf(jf, "  \"exist_deleted\": %d,\n", exist_deleted);
            fprintf(jf, "  \"us_per_tick\": %.3f\n", (t_ticks_ms * 1000.0) / num_ticks);
            fprintf(jf, "}\n");
            fclose(jf);
        }
    }
    return 0;
}
