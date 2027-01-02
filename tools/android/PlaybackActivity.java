package com.opticks.playback;

import android.app.NativeActivity;
import android.graphics.Color;
import android.graphics.Rect;
import android.os.Bundle;
import android.view.Gravity;
import android.view.SurfaceView;
import android.view.View;
import android.view.Window;
import android.view.WindowInsets;
import android.view.WindowInsetsController;
import android.widget.FrameLayout;

/** Android 11+ playback. The off setting is for same-APK profiling. */
public final class PlaybackActivity extends NativeActivity {
    private boolean immersive;

    @Override
    @SuppressWarnings("deprecation") // Also lay out behind the bars on Android 11–14.
    protected void onCreate(Bundle state) {
        immersive = getIntent().getBooleanExtra("opticks.immersive", true);
        boolean scene = immersive && getIntent().getBooleanExtra("opticks.surface", false);
        if (scene) {
            // Otherwise the decor's title bar shifts the centered image down.
            setTheme(android.R.style.Theme_Material_NoActionBar_Fullscreen);
            requestWindowFeature(Window.FEATURE_NO_TITLE);
        }
        super.onCreate(state);
        if (immersive) {
            getWindow().setDecorFitsSystemWindows(false);
            hideBars();
        }
        if (scene && !isInMultiWindowMode() && !isInPictureInPictureMode()) attachScene();
    }

    @SuppressWarnings("deprecation")
    private void attachScene() {
        Window window = getWindow();
        Rect bounds = getWindowManager().getCurrentWindowMetrics().getBounds();
        int unit = Math.min(bounds.width() / 16, bounds.height() / 9);
        if (unit == 0) return;
        window.setNavigationBarContrastEnforced(false);
        window.setStatusBarContrastEnforced(false);
        window.setNavigationBarColor(Color.BLACK);
        window.setStatusBarColor(Color.BLACK);
        window.getDecorView().setSystemUiVisibility(View.SYSTEM_UI_FLAG_LAYOUT_STABLE
                | View.SYSTEM_UI_FLAG_LAYOUT_HIDE_NAVIGATION | View.SYSTEM_UI_FLAG_LAYOUT_FULLSCREEN);

        // The window keeps the black bars. Only the child forwards callbacks to
        // NativeActivity, which still sets the Vulkan buffer extent and frame rate.
        window.takeSurface(null);
        FrameLayout background = new FrameLayout(this);
        background.setBackgroundColor(Color.BLACK);
        SurfaceView scene = new SurfaceView(this);
        scene.setZOrderOnTop(true);
        scene.getHolder().addCallback(this);
        background.addView(scene, new FrameLayout.LayoutParams(16 * unit, 9 * unit, Gravity.CENTER));
        background.addOnLayoutChangeListener((view, l, t, r, b, oldL, oldT, oldR, oldB) -> {
            int scale = Math.min((r - l) / 16, (b - t) / 9);
            FrameLayout.LayoutParams params = (FrameLayout.LayoutParams) scene.getLayoutParams();
            if (scale > 0 && (params.width != 16 * scale || params.height != 9 * scale)) {
                params.width = 16 * scale;
                params.height = 9 * scale;
                scene.setLayoutParams(params);
            }
        });
        addContentView(background, new FrameLayout.LayoutParams(
                FrameLayout.LayoutParams.MATCH_PARENT, FrameLayout.LayoutParams.MATCH_PARENT));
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
