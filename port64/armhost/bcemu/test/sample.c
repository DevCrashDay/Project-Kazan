/* ARM32 test library standing in for libBattleCore.so: imports libc, math, liblog,
 * uses a C++-style static constructor, floats (softfp), a JNI call, and a
 * compute-heavy "battle tick" for timing. */
typedef unsigned int size_t;
void *malloc(size_t); void free(void *); void *memcpy(void *, const void *, size_t);
void *memset(void *, int, size_t); float sinf(float); float sqrtf(float);
int snprintf(char *, size_t, const char *, ...); int __android_log_print(int, const char *, const char *, ...);

typedef void *JNIEnvTab; typedef JNIEnvTab *JNIEnv; typedef void *VMTab; typedef VMTab *JavaVM;
static JNIEnv *g_env; static int g_inited;

__attribute__((constructor)) static void ctor(void) { g_inited = 1234; }

int BC_Inited(void) { return g_inited; }
float BC_Scale(float a, float b) { return a * b + 0.5f; }
double BC_Hyp(double a, double b) { return (double)sqrtf((float)(a * a + b * b)); }

typedef struct { float x, y, vx, vy; int hp; } Fighter;
static Fighter *g_f;

int BC_Create(int n) {
    g_f = malloc(sizeof(Fighter) * n);
    memset(g_f, 0, sizeof(Fighter) * n);
    for (int i = 0; i < n; i++) { g_f[i].hp = 1000; g_f[i].vx = 0.01f * i; }
    char buf[64];
    snprintf(buf, sizeof buf, "created %d fighters, first hp=%d f=%.2f", n, g_f[0].hp, 1.5);
    __android_log_print(4, "BattleCore", "%s (%s)", buf, "ok");
    return n;
}

/* one simulation frame: heavier than a real fight tick on purpose */
int BC_Tick(int n, int iters) {
    int sum = 0;
    for (int k = 0; k < iters; k++)
        for (int i = 0; i < n; i++) {
            Fighter *f = &g_f[i];
            f->x += f->vx; f->y += sinf(f->x) * 0.1f;
            if (f->x > 10.0f) { f->x = 0; f->hp -= 3; }
            sum += f->hp;
        }
    return sum;
}

int BC_Snapshot(void *dst, int n) { memcpy(dst, g_f, sizeof(Fighter) * n); return sizeof(Fighter) * n; }

/* JNI: FindClass(6), GetStaticMethodID(113), CallStaticIntMethod(129) */
typedef void *(*FindClass_t)(JNIEnv *, const char *);
typedef void *(*GetSMID_t)(JNIEnv *, void *, const char *, const char *);
typedef int (*CallSInt_t)(JNIEnv *, void *, void *, ...);
int JNI_OnLoad(JavaVM *vm, void *reserved) {
    typedef int (*GetEnv_t)(JavaVM *, void **, int);
    ((GetEnv_t)(*vm)[6])(vm, (void **)&g_env, 0x10006);
    if (g_env) { extern int BC_Register(void); BC_Register(); }
    return 0x10006;
}
int BC_SendToJava(int value) {
    void *cls = ((FindClass_t)(*g_env)[6])(g_env, "com/ext/networkplugin/NetworkManager");
    void *mid = ((GetSMID_t)(*g_env)[113])(g_env, cls, "Send", "(I)I");
    return ((CallSInt_t)(*g_env)[129])(g_env, cls, mid, value);
}

int BC_Missing(void) { extern int some_unknown_func(int); return some_unknown_func(1); }
int BC_Guarded(int n) { char buf[64]; for (int i = 0; i < 64; i++) buf[i] = (char)(n + i); return buf[n & 63]; }

/* JNI natives: one exported Java_* symbol, one registered with RegisterNatives(215).
 * GetArrayLength(171), GetByteArrayElements(184), ReleaseByteArrayElements(192). */
typedef int (*GetLen_t)(JNIEnv *, void *);
typedef signed char *(*GetBytes_t)(JNIEnv *, void *, unsigned char *);
typedef void (*RelBytes_t)(JNIEnv *, void *, signed char *, int);
int Java_com_ext_networkplugin_NetworkManager_sumBytes(JNIEnv *env, void *cls, void *arr) {
    int n = ((GetLen_t)(*env)[171])(env, arr);
    signed char *b = ((GetBytes_t)(*env)[184])(env, arr, 0);
    int s = 0;
    for (int i = 0; i < n; i++) { s += b[i]; b[i] = (signed char)(b[i] * 2); }
    ((RelBytes_t)(*env)[192])(env, arr, b, 0);
    return s;
}
static int native_tick(JNIEnv *env, void *cls, int x) { return BC_SendToJava(x) + 1; }
typedef struct { const char *name, *sig; void *fn; } NM;
typedef int (*RegNat_t)(JNIEnv *, void *, const NM *, int);
int BC_Register(void) {
    static const NM m[] = { { "nativeTick", "(I)I", (void *)native_tick } };
    void *cls = ((FindClass_t)(*g_env)[6])(g_env, "com/ext/networkplugin/NetworkManager");
    return ((RegNat_t)(*g_env)[215])(g_env, cls, m, 1);
}

/* Re-entry: guest -> Java Reenter(I)I -> Java native addOne -> guest -> back */
int Java_com_ext_networkplugin_NetworkManager_addOne(JNIEnv *env, void *cls, int x) { return x + 1; }
int BC_Reenter(int x) {
    void *cls = ((FindClass_t)(*g_env)[6])(g_env, "com/ext/networkplugin/NetworkManager");
    void *mid = ((GetSMID_t)(*g_env)[113])(g_env, cls, "Reenter", "(I)I");
    return ((CallSInt_t)(*g_env)[129])(g_env, cls, mid, x) + 100;
}
int Java_com_ext_networkplugin_NetworkManager_reenter(JNIEnv *env, void *cls, int x) { return BC_Reenter(x); }
