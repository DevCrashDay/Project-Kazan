package com.kzn.armhost;

import android.app.Activity;
import android.content.Intent;
import android.os.Bundle;
import android.util.Log;
import android.widget.Button;
import android.widget.LinearLayout;
import android.widget.TextView;

import java.io.File;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.InputStream;

/**
 * Loads the arm64 runtime and runs the original 32-bit libBattleCore.so inside
 * it. A button starts the Unity bootstrap probe in a separate process.
 */
public class MainActivity extends Activity {
    static {
        System.loadLibrary("armhost");
    }

    private native String nativeRun(String libPath);
    public native int guestProbe(String libDir);

    @Override
    protected void onCreate(Bundle saved) {
        super.onCreate(saved);

        LinearLayout layout = new LinearLayout(this);
        layout.setOrientation(LinearLayout.VERTICAL);

        final TextView view = new TextView(this);
        view.setText("armhost: starting\nABI " + android.os.Build.SUPPORTED_ABIS[0]);
        layout.addView(view);

        Button unity = new Button(this);
        unity.setText("Run Unity bootstrap probe");
        unity.setOnClickListener(new android.view.View.OnClickListener() {
            public void onClick(android.view.View v) {
                startActivity(new Intent(MainActivity.this, UnityActivity.class));
            }
        });
        layout.addView(unity);
        setContentView(layout);

        new Thread(new Runnable() {
            public void run() {
                String result;
                try {
                    File target = new File(getFilesDir(), "libBattleCore.so");
                    copyAsset("libBattleCore.so", target);
                    copyAsset("libegltest.so", new File(getFilesDir(), "libegltest.so"));
                    result = nativeRun(target.getAbsolutePath());
                    // Java -> guest: an ART thread calling 32-bit ARM code.
                    int probe = guestProbe(getFilesDir().getAbsolutePath());
                    result += "\njava->guest: guest_egl_probe -> " + probe;
                } catch (Throwable t) {
                    result = "EXCEPTION\n" + Log.getStackTraceString(t);
                }
                final String text = result;
                Log.i("armhost", text);
                runOnUiThread(new Runnable() {
                    public void run() { view.setText(text); }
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
