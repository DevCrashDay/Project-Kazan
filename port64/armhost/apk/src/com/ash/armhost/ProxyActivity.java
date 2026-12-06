package com.kzn.armhost;

import android.app.Activity;
import android.os.Bundle;
import android.util.Log;
import android.widget.TextView;

import java.io.File;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.InputStream;

import dalvik.system.InMemoryDexClassLoader;
import java.io.ByteArrayOutputStream;
import java.nio.ByteBuffer;

/**
 * Loads the game's own Java from its dex and tries to bring UnityPlayer up.
 *
 * Nothing is executed into the guest from here: the point is to find out which
 * native methods ART asks for, and in what order, so the JNI bridge can be built
 * against evidence instead of guesses.
 */
public class ProxyActivity extends Activity {
    private static final String[] DEX = { "classes.dex", "classes2.dex" };

    /**
     * Round 139: `adb shell kill -3 <pid>` is denied for the shell user on this
     * image (no su, ro.secure=1), so the ART side of the stalled-frame-loop
     * comparison is produced from inside the process instead: the same
     * Thread.getAllStackTraces() data SIGQUIT would print, one block per dump.
     * Thread.getId() is ART's Java thread id, NOT the Linux tid (the main thread
     * is id 2 here, its Linux tid is the process id); the Linux tid of a Java
     * thread has to come from /proc/&lt;pid&gt;/task, and the guest dump names the
     * tid it bound to each guest CPU.
     */
    private static void dumpJavaThreads(String why) {
        logBoth("=== JAVA THREADS " + why + " ===");
        try {
            java.util.Map<Thread, StackTraceElement[]> all =
                    Thread.getAllStackTraces();
            for (java.util.Map.Entry<Thread, StackTraceElement[]> e : all.entrySet()) {
                Thread t = e.getKey();
                logBoth("java thread tid=" + t.getId() + " \"" + t.getName()
                        + "\" state=" + t.getState() + " daemon=" + t.isDaemon()
                        + " priority=" + t.getPriority());
                for (StackTraceElement f : e.getValue())
                    logBoth("    at " + f);
            }
        } catch (Throwable t) {
            logBoth("java thread dump failed: " + t);
        }
        logBoth("=== END JAVA THREADS " + why + " ===");
    }

    static {
        // Do NOT load "main" here: ART keeps a library->classloader map, so a
        // library loaded by this class loader cannot be opened again from the
        // game's own loader. UnityPlayer's static initialiser loads it itself,
        // resolved through the InMemoryDexClassLoader's library search path.
        System.loadLibrary("armhost");
    }

    private native int nativeBind(Class unityPlayer, Class nativeLoader, String libDir);
    private native void nativeSetLoader(ClassLoader loader);

    // Round 141: the native runtime mirrors every LOGE/LOGI into a file the
    // phone's owner can pull without root. ProxyActivity passes the real
    // app-specific paths; the native side has a literal fallback if these calls
    // never happen.
    private static native void nativeSetLogPath(String path);
    private static native void nativeSetLogPathInternal(String path);
    private static native void nativeLog(String tag, String text);

    /** Opens the external log file (primary) and the internal mirror. */
    private void openLogFiles() {
        String ext = null;
        try {
            File d = getExternalFilesDir(null);
            if (d != null) ext = new File(d, "armhost.log").getAbsolutePath();
        } catch (Throwable t) {
            Log.w("armhost", "getExternalFilesDir failed: " + t);
        }
        if (ext == null)
            ext = "/storage/emulated/0/Android/data/com.kzn.armhost/files/armhost.log";
        try {
            nativeSetLogPath(ext);
        } catch (Throwable t) {
            Log.w("armhost", "nativeSetLogPath failed: " + t);
        }
        try {
            nativeSetLogPathInternal(
                    new File(getFilesDir(), "armhost.log").getAbsolutePath());
        } catch (Throwable t) {
            Log.w("armhost", "nativeSetLogPathInternal failed: " + t);
        }
    }

    /** Log.i plus the same line in the pullable file. */
    private static void logBoth(String line) {
        Log.i("armhost", line);
        try {
            nativeLog("armhost", line);
        } catch (Throwable t) {
            // the native sink is best-effort: logcat must never be lost to it
        }
    }

    /**
     * Round 243: true once this activity has written UnityPlayer.currentActivity.
     * Read by the JNI bridge (GetStaticObjectField probe) so every field read can
     * log whether an assertion had happened yet.
     */
    public static volatile boolean activityAsserted = false;

    /**
     * Round 241/243: UnityPlayer.currentActivity is the static field the player's
     * Activity constructor normally fills in; this harness constructs the player
     * from a Context, so it stays null unless we write it. Re-asserted at the
     * lifecycle points below so the probe can tell "never set" from "cleared".
     */
    private void assertCurrentActivity(Class<?> up, String why, StringBuilder sb) {
        try {
            java.lang.reflect.Field ca = up.getDeclaredField("currentActivity");
            ca.setAccessible(true);
            ca.set(null, ProxyActivity.this);
            activityAsserted = true;
            Object v = ca.get(null);
            if (sb != null) sb.append("currentActivity asserted (").append(why).append("): ")
                              .append(v).append('\n');
            logBoth("currentActivity asserted (" + why + "): " + v);
        } catch (Throwable t) {
            if (sb != null) sb.append("currentActivity NOT set (").append(why).append("): ")
                              .append(t).append('\n');
            logBoth("currentActivity NOT set (" + why + "): " + t);
        }
    }

    @Override
    protected void onCreate(Bundle saved) {
        super.onCreate(saved);
        // First thing: without this a crash before nativeBind leaves nothing on
        // a phone but an unreachable logcat buffer.
        openLogFiles();
        final TextView view = new TextView(this);
        view.setText("proxy probe: starting");
        setContentView(view);
        // The TextView is replaced by the Unity view below, so it stops
        // being attached and View.post* would queue work that never runs.
        final android.os.Handler uiHandler =
                new android.os.Handler(android.os.Looper.getMainLooper());

        // Everything on the UI thread: UnityPlayer constructs a PhoneStateListener
        // which needs a Looper, so a background thread fails before it reaches
        // anything interesting.
        {
            {
                StringBuilder sb = new StringBuilder();
                try {
                    // Android 14+ refuses to load a *writable* dex file, so the
                    // game's classes go through InMemoryDexClassLoader instead of
                    // being copied to disk.
                    ByteBuffer[] bufs = new ByteBuffer[DEX.length];
                    for (int i = 0; i < DEX.length; i++) bufs[i] = readAsset(DEX[i]);
                    // The library search path matters: System.loadLibrary() inside
                    // a class resolves against *its own* class loader's library
                    // path. Without one, UnityPlayer's static initialiser gets
                    // UnsatisfiedLinkError for "main" and marks the player as not
                    // loaded.
                    // Round 180: InMemoryDexClassLoader(ByteBuffer[], String,
                    // ClassLoader) only exists from API 29. On API 28 (LDPlayer 9,
                    // and stock Android 9) it throws NoSuchMethodError and the
                    // whole proxy dies before anything else runs. DexClassLoader
                    // takes a library search path on every API level, which is why
                    // it is the fallback rather than the 2-arg in-memory form.
                    ClassLoader loader;
                    try {
                        loader = new InMemoryDexClassLoader(
                                bufs, getApplicationInfo().nativeLibraryDir, getClassLoader());
                    } catch (NoSuchMethodError api29Only) {
                        StringBuilder dexPath = new StringBuilder();
                        for (int i = 0; i < DEX.length; i++) {
                            File f = new File(getFilesDir(), "proxy" + i + ".dex");
                            ByteBuffer b = bufs[i].duplicate();
                            b.position(0);
                            byte[] tmp = new byte[b.remaining()];
                            b.get(tmp);
                            java.io.FileOutputStream o = new java.io.FileOutputStream(f);
                            o.write(tmp);
                            o.close();
                            if (i > 0) dexPath.append(File.pathSeparator);
                            dexPath.append(f.getAbsolutePath());
                        }
                        loader = new dalvik.system.DexClassLoader(dexPath.toString(), null,
                                getApplicationInfo().nativeLibraryDir, getClassLoader());
                        sb.append("dex: DexClassLoader fallback on API ")
                          .append(android.os.Build.VERSION.SDK_INT).append('\n');
                    }
                    sb.append("dex: ").append(DEX.length).append(" loaded in memory\n");
                    nativeSetLoader(loader);
                    // The guest libraries have to be on disk for emu_load(), and
                    // the engine dlopen()s several of them *by name* while it
                    // starts (libmono above all). Copy every one of them.
                    String[] libs = getAssets().list("libs");
                    if (libs != null) {
                        for (String lib : libs) {
                            copyAsset("libs/" + lib, new File(getFilesDir(), lib));
                        }
                        sb.append("guest libraries: ").append(libs.length)
                          .append(" copied\n");
                    } else {
                        copyAsset("libmain.so", new File(getFilesDir(), "libmain.so"));
                        copyAsset("libunity.so", new File(getFilesDir(), "libunity.so"));
                    }
                    // Mono reads the managed assemblies through a path of the
                    // form <apk>/assets/bin/Data/Managed/..., which no filesystem
                    // can serve, so Mono gets an empty image and reports an
                    // "invalid CIL image". The managed tree is small, so it is
                    // copied out here and the path is redirected in h_open().
                    //
                    // Round 159: the log of a 240 s run shows **96 distinct stats
                    // inside the APK fail** - bin/Data/level0, globalgamemanagers,
                    // sharedassets0.assets, Resources/unity_builtin_extra, "unity
                    // default resources", 10 hash-named data files and every
                    // .res/.resG/.resS/.splitN variant - and the guest logs
                    // "[TekkenOffline] meta table missing: Levels" right before the
                    // deserializer is handed an all-zero record. So the tree can be
                    // copied whole with armhost.datafull=1.
                    //
                    // Measured with armhost.datafull=1 (log-161-datatree.txt):
                    // "data tree: 2090 files copied", then 13x
                    // "Could not allocate memory: System out of memory!" and only
                    // 2 completed frames against 63 for the Managed-only default.
                    // The game does read the data once it is there, and then its
                    // own heap gives out - so the default stays Managed-only until
                    // the guest heap is the thing being measured. Both paths are
                    // kept so the comparison can be repeated; the property is read
                    // once, here, and nothing else depends on it.
                    boolean fullData = "1".equals(getProp("armhost.datafull"));
                    String dataAsset = fullData ? "bin/Data" : "bin/Data/Managed";
                    int managed = copyTree(dataAsset,
                            new File(getFilesDir(), "assets/bin/Data"));
                    sb.append(fullData ? "data tree: " : "managed assemblies: ")
                      .append(managed).append(" files copied\n");
                    // Round 176: Android's AssetManager presents a file stored as
                    // <name>.split0 .. <name>.splitN as ONE stream, and Unity reads
                    // straight across the chunk boundaries. Our file layer serves
                    // whatever real file exists, so a read of 12 MiB returned the
                    // remainder of one chunk (462,848 B) and the next read returned
                    // 0 - after which Unity logs "The file ... is corrupted!" and
                    // "[Position out of bounds!]" and builds a DynamicArray from
                    // garbage (memalign(16, 117740875) -> System out of memory).
                    // Coalescing at extraction time fixes read/lseek/stat at once,
                    // because the guest then sees a normal single file.
                    if (fullData) {
                        int made = coalesceSplits(new File(getFilesDir(), "assets/bin/Data"));
                        sb.append("coalesced split series: ").append(made).append('\n');
                    }
                    // Round 210: the local backend (TekkenOffline) reads its metadata
                    // from assets/tekkenoffline/meta/_index.json plus one file per
                    // table, and logs "meta table missing: Levels" when a table is
                    // absent. 245 such files exist in the tree and the capture shows no
                    // open() of ANY tekkenoffline path - because only bin/Data was ever
                    // extracted. Copy that tree out too.
                    if (fullData) {
                        int tn = copyTree("tekkenoffline/meta",
                                new File(getFilesDir(), "assets/tekkenoffline/meta"));
                        sb.append("tekkenoffline data: ").append(tn).append(" files copied\n");
                    }
                    Class<?> nl = loader.loadClass("com.unity3d.player.NativeLoader");
                    Class<?> up = loader.loadClass("com.unity3d.player.UnityPlayer");
                    sb.append("loaded ").append(up.getName()).append('\n');
                    sb.append("super: ").append(up.getSuperclass()).append('\n');

                    // Bind the guest's natives *before* constructing the player:
                    // its constructor calls NativeLoader.load(), and that has to
                    // resolve into the emulator.
                    int bound = nativeBind(up, nl, getFilesDir().getAbsolutePath());
                    sb.append("nativeBind -> ").append(bound).append('\n');

                    Object instance = up.getConstructor(android.content.Context.class)
                            .newInstance(ProxyActivity.this);
                    sb.append("constructed: ").append(instance).append('\n');

                    // Round 241: UnityPlayer.currentActivity is the static field the
                    // player's own Activity constructor normally fills in. This harness
                    // constructs the player from a Context (this activity is not a
                    // UnityPlayerActivity), so the field stays null, and any guest code
                    // that reads it - CRI does, to ask Android for the fast-mixer path -
                    // gets null and then calls GetRawObject() on it (round 239 measured
                    // that NullReferenceException inside CriWareInitializer.Initialize).
                    // The field is plain Java state owned by this activity, so set it
                    // here rather than intercepting JNI reads of it.
                    assertCurrentActivity(up, "construct", sb);

                    if (bound == 1) {
                        // The constructor already ran initJni() and created the
                        // player's own SurfaceView, so the view is handed to the
                        // window as it is: adding another SurfaceView on top both
                        // hides Unity's and hands the engine a surface it does
                        // not own.
                        setContentView((android.view.View) instance);
                        sb.append("UnityPlayer view attached (").append(instance)
                          .append(")\n");
                        final Object player0 = instance;
                        // A real Unity activity forwards the window lifecycle to
                        // the player: windowFocusChanged() and resume() are what
                        // arm the engine (UnityPlayer.f() -> UnityPlayer$e.b()),
                        // and the idle handler then drives nativeRender itself.
                        // Delivered later, once UnityMain exists: see below.
                        // A real Unity activity hands the engine its lifecycle in
                        // this order: attach the view, tell the player that the
                        // window has focus, then resume() it. resume() is what
                        // starts the player: it sets the "running"/"window" flags
                        // that gate UnityPlayer$e's idle handler, and that idle
                        // handler is the engine's own render pump (it calls
                        // nativeRender and re-arms itself, on the UnityMain
                        // looper, one frame at a time).
                        //
                        // Driving nativeRender from here as well made two
                        // renderers initialise at once and corrupted the engine,
                        // so this activity starts the engine and then stays out
                        // of the way: Unity's own pump owns the frame loop.
                        final Object player = instance;
                        // resume() is what starts the player: it sets the
                        // "running"/"window" flags that gate UnityPlayer$e's idle
                        // handler, and that idle handler *is* the engine's render
                        // pump (it calls nativeRender and re-arms itself, on the
                        // UnityMain looper, one frame at a time). Driving
                        // nativeRender from here as well gave the engine two
                        // renderers and corrupted it, so this activity starts the
                        // engine and then stays out of the way.
                        uiHandler.postDelayed(new Runnable() {
                            public void run() {
                                try {
                                    up.getMethod("resume").invoke(player);
                                    logBoth("resume() ok");
                                    // Round 243: re-assert once the engine is running, so the
                                    // probe can tell an assertion that was cleared from one
                                    // that never reached this class.
                                    assertCurrentActivity(up, "resume", null);
                                } catch (Throwable t) {
                                    logBoth("resume() failed: " + t
                                            + (t.getCause() != null
                                               ? " / " + t.getCause() : ""));
                                }
                            }
                        }, 100);
                        // The surface has to reach the engine *after* the player
                        // object exists. Unity's own Java calls
                        // nativeRecreateGfxState() from the SurfaceHolder callback
                        // during setContentView(), which happens before the first
                        // nativeRender() has created the player, so the surface is
                        // dropped: the guest then has no window, no GfxDevice, no
                        // GL, and its main loop waits for a render thread that was
                        // never started. Re-deliver the surface once the player is
                        // up.
                        final java.lang.reflect.Method recreate =
                                up.getDeclaredMethod("nativeRecreateGfxState",
                                                     int.class, android.view.Surface.class);
                        recreate.setAccessible(true);
                        uiHandler.postDelayed(new Runnable() {
                            int tries;
                            public void run() {
                                try {
                                    android.view.Surface surface = null;
                                    if (player instanceof android.view.ViewGroup) {
                                        android.view.ViewGroup g = (android.view.ViewGroup) player;
                                        for (int i = 0; i < g.getChildCount() && surface == null; i++) {
                                            android.view.View ch = g.getChildAt(i);
                                            if (ch instanceof android.view.SurfaceView) {
                                                android.view.SurfaceHolder h =
                                                        ((android.view.SurfaceView) ch).getHolder();
                                                if (h.getSurface() != null && h.getSurface().isValid())
                                                    surface = h.getSurface();
                                            }
                                        }
                                    }
                                    if (surface != null) {
                                        recreate.invoke(player, 0, surface);
                                        logBoth("surface re-delivered to the engine ("
                                                + surface + ")");
                                        // Round 243: second post-start assertion.
                                        assertCurrentActivity(up, "surface", null);
                                    } else {
                                        logBoth("no valid Surface yet (try " + tries + ")");
                                    }
                                } catch (Throwable t) {
                                    logBoth("surface re-delivery failed: " + t);
                                }
                                if (++tries < 6) uiHandler.postDelayed(this, 1000);
                            }
                        }, 1500);
                        // UnityPlayer.windowFocusChanged(boolean) posts FOCUS_GAINED
                        // to UnityPlayer$e.a, the Handler that UnityMain creates in
                        // its run(). Calling it before that throws (the NPE we saw
                        // as InvocationTargetException) and the message is lost, so
                        // the engine never receives nativeFocusChanged(true). Wait
                        // for the Handler, then call it; then deliver the native
                        // directly as well, because the engine's focus flag is what
                        // gates its first frame.
                        uiHandler.postDelayed(new Runnable() {
                            int tries;
                            public void run() {
                                boolean ready = false;
                                try {
                                    java.lang.reflect.Field fp =
                                            up.getDeclaredField("a");
                                    fp.setAccessible(true);
                                    Object pump = fp.get(player);
                                    if (pump != null) {
                                        java.lang.reflect.Field fh = pump.getClass()
                                                .getDeclaredField("a");
                                        fh.setAccessible(true);
                                        ready = fh.get(pump) != null;
                                    }
                                } catch (Throwable t) {
                                    // not ready yet
                                }
                                if (!ready && ++tries < 60) {
                                    uiHandler.postDelayed(this, 100);
                                    return;
                                }
                                try {
                                    up.getMethod("windowFocusChanged", boolean.class)
                                            .invoke(player, Boolean.TRUE);
                                    logBoth("windowFocusChanged(true) ok (wait "
                                            + tries + ")");
                                } catch (Throwable t) {
                                    logBoth("windowFocusChanged failed: " + t
                                            + (t.getCause() != null
                                               ? " / " + t.getCause() : ""));
                                }
                                try {
                                    java.lang.reflect.Method nf = up.getDeclaredMethod(
                                            "nativeFocusChanged", boolean.class);
                                    nf.setAccessible(true);
                                    nf.invoke(player, Boolean.TRUE);
                                    logBoth("nativeFocusChanged(true) delivered");
                                } catch (Throwable t) {
                                    logBoth("nativeFocusChanged direct failed: " + t);
                                }
                            }
                        }, 300);
                        uiHandler.postDelayed(new Runnable() {
                            int ticks;
                            public void run() {
                                logBoth("alive: " + player);
                                // Round 139: two ART-side thread dumps once the
                                // app has parked (~126 s and ~156 s), next to the
                                // armhost.threaddump guest dumps.
                                ticks += 3;
                                if (ticks == 126 || ticks == 156)
                                    dumpJavaThreads("t=" + ticks + "s");
                                uiHandler.postDelayed(this, 3000);
                            }
                        }, 3000);
                    }
                } catch (Throwable t) {
                    sb.append("FAILED: ").append(t).append('\n');
                    sb.append(Log.getStackTraceString(t));
                }
                final String text = sb.toString();
                logBoth(text);
                view.setText(text);
            }
        }
    }

    // Copies an asset subtree (assets/ has no on-disk directory listing, but
    // AssetManager.list() walks it) and returns the number of files copied.
    private int copyTree(String assetPath, File destDir) {
        if (!destDir.exists() && !destDir.mkdirs()) return 0;
        int n = 0;
        try {
            String[] children = getAssets().list(assetPath);
            if (children == null) return 0;
            for (String child : children) {
                String childAsset = assetPath + "/" + child;
                String[] deeper = getAssets().list(childAsset);
                if (deeper != null && deeper.length > 0) {
                    n += copyTree(childAsset, new File(destDir, child));
                } else {
                    copyAsset(childAsset, new File(destDir, child));
                    n++;
                }
            }
        } catch (Exception e) {
            android.util.Log.w("armhost", "copyTree(" + assetPath + ") failed: " + e);
        }
        return n;
    }

    // One property read, via `getprop`, so a test switch needs no rebuild and
    // no hidden API. Called once per launch on the setup path, never per frame.
    private String getProp(String name) {
        try {
            Process p = Runtime.getRuntime().exec(new String[] { "getprop", name });
            java.io.BufferedReader r = new java.io.BufferedReader(
                    new java.io.InputStreamReader(p.getInputStream()));
            String v = r.readLine();
            r.close();
            p.waitFor();
            return v == null ? "" : v.trim();
        } catch (Exception e) {
            return "";
        }
    }

    // Round 176: rebuild "<name>.split0..N" into a single "<name>" file, which is
    // what Android's AssetManager exposes to the engine. Idempotent: the merged
    // file is skipped when it already exists and is longer than its first chunk.
    private int coalesceSplits(File dir) {
        int made = 0;
        File[] children = dir.listFiles();
        if (children == null) return 0;
        for (File c : children) {
            if (c.isDirectory()) { made += coalesceSplits(c); continue; }
            String n = c.getName();
            if (!n.endsWith(".split0")) continue;
            String base = n.substring(0, n.length() - ".split0".length());
            File merged = new File(dir, base);
            if (merged.exists() && merged.length() > c.length()) continue;
            try {
                FileOutputStream out = new java.io.FileOutputStream(merged);
                byte[] buf = new byte[1 << 20];
                for (int i = 0; ; i++) {
                    File part = new File(dir, base + ".split" + i);
                    if (!part.exists()) break;
                    java.io.FileInputStream in = new java.io.FileInputStream(part);
                    int r;
                    while ((r = in.read(buf)) > 0) out.write(buf, 0, r);
                    in.close();
                }
                out.close();
                made++;
            } catch (Exception e) {
                android.util.Log.w("armhost", "coalesce " + base + " failed: " + e);
            }
        }
        return made;
    }

    private void copyAsset(String name, File dst) throws IOException {
        InputStream in = getAssets().open(name);
        FileOutputStream out = new FileOutputStream(dst);
        byte[] buf = new byte[1 << 16];
        int n;
        while ((n = in.read(buf)) > 0) out.write(buf, 0, n);
        out.close();
        in.close();
    }

    private ByteBuffer readAsset(String name) throws IOException {
        InputStream in = getAssets().open(name);
        ByteArrayOutputStream bos = new ByteArrayOutputStream(1 << 20);
        byte[] buf = new byte[1 << 16];
        int n;
        while ((n = in.read(buf)) > 0) bos.write(buf, 0, n);
        in.close();
        return ByteBuffer.wrap(bos.toByteArray());
    }
}
