package za.co.raavivi.glint;

import android.app.AlertDialog;
import android.app.NativeActivity;
import android.content.DialogInterface;
import android.os.Bundle;
import android.text.InputType;
import android.view.View;
import android.view.WindowManager;
import android.widget.EditText;

/**
 * The Glint activity: a NativeActivity with one Java nicety - a text dialog
 * with the platform IME for entering the console address (Dear ImGui has no
 * Android soft-keyboard backend). Also keeps the screen on and the system
 * bars out of the way while streaming.
 */
public class GlintActivity extends NativeActivity {
    static {
        System.loadLibrary("glint");
    }

    /** Shows a text dialog; blocks the calling (native) thread until done.
     *  Returns the entered text, or null when cancelled. */
    public String promptText(final String title, final String current) {
        final Object lock = new Object();
        final String[] result = new String[1];
        final boolean[] done = {false};
        runOnUiThread(new Runnable() {
            @Override
            public void run() {
                final EditText input = new EditText(GlintActivity.this);
                input.setInputType(InputType.TYPE_CLASS_TEXT | InputType.TYPE_TEXT_VARIATION_URI);
                input.setText(current);
                input.setSelection(input.getText().length());
                DialogInterface.OnClickListener ok = new DialogInterface.OnClickListener() {
                    @Override
                    public void onClick(DialogInterface dialog, int which) {
                        result[0] = input.getText().toString();
                        finish();
                    }
                    private void finish() {
                        synchronized (lock) {
                            done[0] = true;
                            lock.notifyAll();
                        }
                    }
                };
                DialogInterface.OnClickListener cancel = new DialogInterface.OnClickListener() {
                    @Override
                    public void onClick(DialogInterface dialog, int which) {
                        result[0] = null;
                        synchronized (lock) {
                            done[0] = true;
                            lock.notifyAll();
                        }
                    }
                };
                DialogInterface.OnCancelListener onCancel = new DialogInterface.OnCancelListener() {
                    @Override
                    public void onCancel(DialogInterface dialog) {
                        result[0] = null;
                        synchronized (lock) {
                            done[0] = true;
                            lock.notifyAll();
                        }
                    }
                };
                new AlertDialog.Builder(GlintActivity.this)
                        .setTitle(title)
                        .setView(input)
                        .setPositiveButton("OK", ok)
                        .setNegativeButton("Cancel", cancel)
                        .setOnCancelListener(onCancel)
                        .show();
            }
        });
        synchronized (lock) {
            while (!done[0]) {
                try {
                    lock.wait();
                } catch (InterruptedException e) {
                    Thread.currentThread().interrupt();
                    break;
                }
            }
        }
        return result[0];
    }

    @Override
    protected void onCreate(Bundle savedInstanceState) {
        super.onCreate(savedInstanceState);
        // The stream is watched for hours at a time.
        getWindow().addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON);
        hideSystemUi();
    }

    @Override
    public void onWindowFocusChanged(boolean hasFocus) {
        super.onWindowFocusChanged(hasFocus);
        if (hasFocus) hideSystemUi();
    }

    private void hideSystemUi() {
        View decor = getWindow().getDecorView();
        decor.setSystemUiVisibility(View.SYSTEM_UI_FLAG_IMMERSIVE_STICKY
                | View.SYSTEM_UI_FLAG_FULLSCREEN
                | View.SYSTEM_UI_FLAG_HIDE_NAVIGATION
                | View.SYSTEM_UI_FLAG_LAYOUT_STABLE
                | View.SYSTEM_UI_FLAG_LAYOUT_FULLSCREEN
                | View.SYSTEM_UI_FLAG_LAYOUT_HIDE_NAVIGATION);
    }
}
