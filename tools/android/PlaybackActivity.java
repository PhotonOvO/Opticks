package com.opticks.playback;

import android.app.NativeActivity;
import android.os.Bundle;
import android.view.WindowInsets;
import android.view.WindowInsetsController;

/** Android 11+ playback. The off setting is for same-APK profiling. */
public final class PlaybackActivity extends NativeActivity {
    private boolean immersive;

    @Override
    @SuppressWarnings("deprecation") // Also lay out behind the bars on Android 11–14.
    protected void onCreate(Bundle state) {
        super.onCreate(state);
        immersive = getIntent().getBooleanExtra("opticks.immersive", true);
        if (immersive) {
            getWindow().setDecorFitsSystemWindows(false);
            hideBars();
        }
    }

    @Override
    public void onWindowFocusChanged(boolean focused) {
        super.onWindowFocusChanged(focused);
        if (focused && immersive) hideBars();
    }

    private void hideBars() {
        WindowInsetsController controller = getWindow().getInsetsController();
        if (controller == null) return;
        controller.setSystemBarsBehavior(WindowInsetsController.BEHAVIOR_SHOW_TRANSIENT_BARS_BY_SWIPE);
        controller.hide(WindowInsets.Type.systemBars());
    }
}
