package com.kzn.armhost;

import android.app.Activity;
import android.os.Bundle;
import android.util.Log;
import android.widget.TextView;

import java.io.File;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.InputStream;

/**
 * Runs the Unity bootstrap probe in a process of its own, so a fault in the
 * translator (libhoudini on x86 hosts) does not take the whole app down.
 */
public class UnityActivity extends Activity {
    private static final String[] ASSETS = {
        "libmain.so", "libunity.so", "libegltest.so"
    };

    private native String nativeUnity(String libDir);
    private native String nativeEgl(String libDir);

    static {
        System.loadLibrary("armhost");
    }

    @Override
    protected void onCreate(Bundle saved) {
        super.onCreate(saved);
        final TextView view = new TextView(this);
        view.setText("unity probe: starting");
        setContentView(view);
        new Thread(new Runnable() {
            public void run() {
                String text;
                try {
                    for (String name : ASSETS)
                        copyAsset(name, new File(getFilesDir(), name));
                    text = nativeUnity(getFilesDir().getAbsolutePath())
                         + "\n" + nativeEgl(getFilesDir().getAbsolutePath());
                } catch (Throwable t) {
                    text = "EXCEPTION\n" + Log.getStackTraceString(t);
                }
                final String out = text;
                Log.i("armhost", out);
                runOnUiThread(new Runnable() {
                    public void run() { view.setText(out); }
                });
            }
        }).start();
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
}
