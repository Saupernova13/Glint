package za.co.raavivi.glint;

import android.app.AlertDialog;
import android.app.NativeActivity;
import android.content.DialogInterface;
import android.os.Bundle;
import android.text.InputType;
import android.view.KeyEvent;
import android.view.View;
import android.view.WindowManager;
import android.widget.EditText;
import android.widget.TextView;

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

    /** The dialog's answer, back to native code: the text, or null when cancelled. */
    private static native void nativeTextResult(String text);

    /**
     * Shows a text dialog and returns at once; the answer arrives through
     * nativeTextResult. It must not block: the native thread that calls this
     * also has to answer the glue's window and lifecycle callbacks, which the
     * UI thread waits on (a rotation while a blocking dialog is open is an ANR).
     */
    public void promptText(final String title, final String current) {
        runOnUiThread(new Runnable() {
            @Override
            public void run() {
                final EditText input = new EditText(GlintActivity.this);
                input.setInputType(InputType.TYPE_CLASS_TEXT | InputType.TYPE_TEXT_VARIATION_URI);
                input.setSingleLine(true);
                input.setText(current);
                input.setSelection(input.getText().length());
                final boolean[] answered = {false};
                final AlertDialog dialog = new AlertDialog.Builder(GlintActivity.this)
                        .setTitle(title)
                        .setView(input)
                        .setPositiveButton("Connect", new DialogInterface.OnClickListener() {
                            @Override
                            public void onClick(DialogInterface d, int which) {
                                answered[0] = true;
                                nativeTextResult(input.getText().toString());
                            }
                        })
                        .setNegativeButton("Cancel", null)
                        .create();
                dialog.setOnDismissListener(new DialogInterface.OnDismissListener() {
                    @Override
                    public void onDismiss(DialogInterface d) {
                        if (!answered[0]) nativeTextResult(null);
                    }
                });
                // The keyboard's Go/Enter key confirms, like the desktop text field.
                input.setOnEditorActionListener(new TextView.OnEditorActionListener() {
                    @Override
                    public boolean onEditorAction(TextView v, int actionId, KeyEvent event) {
                        dialog.getButton(AlertDialog.BUTTON_POSITIVE).performClick();
                        return true;
                    }
                });
                dialog.getWindow().setSoftInputMode(WindowManager.LayoutParams.SOFT_INPUT_STATE_VISIBLE);
                dialog.show();
            }
        });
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
