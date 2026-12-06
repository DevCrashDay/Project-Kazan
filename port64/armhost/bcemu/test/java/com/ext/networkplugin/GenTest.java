package com.ext.networkplugin;

/* Loads the generated 64-bit shim the way Android does (System.load -> JNI_OnLoad),
 * with the ARM32 library next to it as libBattleCore_arm32.so. */
public class GenTest {
    static int fails;
    static void check(boolean ok, String what) { System.out.println((ok ? "PASS " : "FAIL ") + what); if (!ok) fails++; }

    public static void main(String[] a) {
        System.load(a[0]);
        byte[] b = { 1, 2, 3, 4 };
        int s = NetworkManager.sumBytes(b);
        check(s == 10 && b[3] == 8, "generated Java_* forwarder, byte[] round trip (sum=" + s + ", b[3]=" + b[3] + ")");
        int t = NetworkManager.nativeTick(20);
        check(t == 41, "generated forwarder for a RegisterNatives method (" + t + ")");
        int r = NetworkManager.reenter(5);
        check(r == 106, "re-entry guest -> Java -> guest native -> back (" + r + ")");
        System.out.println(fails == 0 ? "\nGENERATED SHIM JVM TEST PASSED" : "\nGENERATED SHIM JVM TEST FAILED");
        System.exit(fails);
    }
}
