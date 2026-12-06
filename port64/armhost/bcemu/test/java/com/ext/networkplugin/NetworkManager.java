package com.ext.networkplugin;

/* Stand-in for the game's Java class that libBattleCore talks to. */
public class NetworkManager {
    public static int Send(int v) { System.out.println("  java: Send(" + v + ")"); return v * 2; }
    static native int sumBytes(byte[] b);
    static native int nativeTick(int x);
    static native int bridgeInit(String libPath);
    static native int reenter(int x);
    static native int addOne(int x);
    public static int Reenter(int v) { System.out.println("  java: Reenter(" + v + ") calls back into the guest"); return addOne(v); }

    public static void main(String[] a) {
        System.load(a[0]);
        int fails = 0;
        if (bridgeInit(a[1]) != 0) { System.out.println("FAIL init"); System.exit(1); }
        byte[] b = { 1, 2, 3, 4 };
        int s = sumBytes(b);
        boolean ok = s == 10 && b[3] == 8;
        System.out.println((ok ? "PASS" : "FAIL") + " Java -> guest Java_* export, byte[] in and written back (sum=" + s + ", b[3]=" + b[3] + ")");
        if (!ok) fails++;
        int t = nativeTick(20);
        ok = t == 41;
        System.out.println((ok ? "PASS" : "FAIL") + " Java -> guest RegisterNatives method -> guest -> real Java Send (" + t + ")");
        if (!ok) fails++;
        System.out.println(fails == 0 ? "\nJVM TEST PASSED" : "\nJVM TEST FAILED");
        System.exit(fails);
    }
}
