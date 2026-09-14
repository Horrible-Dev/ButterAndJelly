// SPDX-License-Identifier: GPL-2.0-or-later
package dev.horrible.butterandjelly;

import android.content.pm.PackageManager;
import android.os.Build;
import android.os.Bundle;
import android.view.View;
import android.view.Window;
import android.view.WindowInsets;
import android.view.WindowInsetsController;
import android.view.WindowManager;

import org.libsdl.app.SDLActivity;

// SDL does the work. This names the libraries and takes the screen.
public class MainActivity extends SDLActivity {
    @Override
    protected String[] getLibraries() {
        return new String[] { "SDL2", "main" };
    }

    @Override
    protected void onCreate(Bundle savedInstanceState) {
        super.onCreate(savedInstanceState);

        // The whole panel at all times, so nothing the system draws shrinks
        // it under SDL mid-run. The top inset is applied here rather than by
        // the system, which would take the bottom as well.
        View content = getWindow().getDecorView().findViewById(android.R.id.content);
        content.setOnApplyWindowInsetsListener(new View.OnApplyWindowInsetsListener() {
            @Override
            public WindowInsets onApplyWindowInsets(View view, WindowInsets insets) {
                view.setPadding(0, immersive ? 0 : topInset(insets), 0, 0);
                claimDrawerEdge(view);
                return insets;
            }
        });

        applyImmersive();
    }

    // The drawer opens on a swipe from the left edge, which is the strip
    // gesture navigation takes for Back. Without this the system wins and
    // the swipe never reaches the app. Android caps the total height an app
    // may claim, so this asks for the content area and not the whole side.
    // Back still works from the right edge.
    private void claimDrawerEdge(View view) {
        if (Build.VERSION.SDK_INT < Build.VERSION_CODES.Q) return;
        int w = view.getWidth();
        int h = view.getHeight();
        if (w <= 0 || h <= 0) return;

        int strip = Math.round(28f * getResources().getDisplayMetrics().density);
        java.util.List<android.graphics.Rect> rects = new java.util.ArrayList<>();
        rects.add(new android.graphics.Rect(0, 0, strip, h));
        view.setSystemGestureExclusionRects(rects);
    }

    // Reinstalling the same version has to count as a change, or a
    // development build keeps yesterday's unpacked assets.
    public long buildStamp() {
        try {
            return getPackageManager()
                .getPackageInfo(getPackageName(), 0).lastUpdateTime;
        } catch (PackageManager.NameNotFoundException e) {
            return 0;
        }
    }

    private static int topInset(WindowInsets insets) {
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.R) {
            return insets.getInsets(WindowInsets.Type.statusBars()
                                    | WindowInsets.Type.displayCutout()).top;
        }
        return insets.getSystemWindowInsetTop();
    }

    private boolean askedAboutNotifications;

    // Asked once, the first time music starts. Without it the service still
    // runs and plays; only the notification is Android's bare one.
    private void askAboutNotifications() {
        if (askedAboutNotifications) return;
        askedAboutNotifications = true;

        if (Build.VERSION.SDK_INT < 33) return;
        if (checkSelfPermission(android.Manifest.permission.POST_NOTIFICATIONS)
                == PackageManager.PERMISSION_GRANTED) {
            return;
        }
        requestPermissions(
            new String[] { android.Manifest.permission.POST_NOTIFICATIONS }, 1);
    }

    // ---- the media session, which the native side drives ----

    // Static: it arrives with no activity in hand.
    public static native void nativeTransport(int command);
    public static native void nativeSeek(long positionMs);

    static void transport(int command) {
        if (command != 0) nativeTransport(command);
    }

    static void seek(long positionMs) { nativeSeek(positionMs); }

    public void nowPlaying(final String title, final String artist,
                           final String album, final long durationMs,
                           final String coverPath) {
        runOnUiThread(new Runnable() {
            @Override
            public void run() {
                askAboutNotifications();
                PlaybackService.begin(MainActivity.this, title, artist, album,
                                      durationMs, coverPath);
            }
        });
    }

    public void playbackState(final boolean playing, final long positionMs) {
        runOnUiThread(new Runnable() {
            @Override
            public void run() { PlaybackService.state(playing, positionMs); }
        });
    }

    public void playbackStopped() {
        runOnUiThread(new Runnable() {
            @Override
            public void run() { PlaybackService.end(MainActivity.this); }
        });
    }

    // 0 landscape, 1 portrait, 2 whichever way it is held. USER rather than
    // SENSOR, so a locked rotation stays locked.
    public void setOrientationMode(final int mode) {
        runOnUiThread(new Runnable() {
            @Override
            public void run() {
                final int wanted =
                    mode == 1 ? android.content.pm.ActivityInfo.SCREEN_ORIENTATION_PORTRAIT
                  : mode == 2 ? android.content.pm.ActivityInfo.SCREEN_ORIENTATION_USER
                              : android.content.pm.ActivityInfo.SCREEN_ORIENTATION_LANDSCAPE;
                setRequestedOrientation(wanted);
            }
        });
    }

    @Override
    public void onWindowFocusChanged(boolean hasFocus) {
        super.onWindowFocusChanged(hasFocus);
        if (hasFocus) applyImmersive();
    }

    private boolean immersive;

    // A film takes the whole panel; everything else sits under the status
    // bar. The gesture handle is hidden either way.
    public void setImmersive(final boolean wanted) {
        runOnUiThread(new Runnable() {
            @Override
            public void run() {
                immersive = wanted;
                applyImmersive();
            }
        });
    }

    // The bars come back on their own after a dialog or a task switch, so
    // setting this once is not enough.
    private void applyImmersive() {
        Window window = getWindow();

        // Under the camera only while a film is on.
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.P) {
            WindowManager.LayoutParams params = window.getAttributes();
            params.layoutInDisplayCutoutMode = immersive
                ? WindowManager.LayoutParams.LAYOUT_IN_DISPLAY_CUTOUT_MODE_SHORT_EDGES
                : WindowManager.LayoutParams.LAYOUT_IN_DISPLAY_CUTOUT_MODE_DEFAULT;
            window.setAttributes(params);
        }

        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.R) {
            // Never fitted: the system would take the bottom inset too.
            window.setDecorFitsSystemWindows(false);
            WindowInsetsController controller = window.getInsetsController();
            if (controller != null) {
                controller.setSystemBarsBehavior(
                    WindowInsetsController.BEHAVIOR_SHOW_TRANSIENT_BARS_BY_SWIPE);
                controller.hide(WindowInsets.Type.navigationBars());
                if (immersive) controller.hide(WindowInsets.Type.statusBars());
                else           controller.show(WindowInsets.Type.statusBars());
            }
        } else {
            window.getDecorView().setSystemUiVisibility(
                View.SYSTEM_UI_FLAG_LAYOUT_STABLE
                | View.SYSTEM_UI_FLAG_LAYOUT_HIDE_NAVIGATION
                | View.SYSTEM_UI_FLAG_LAYOUT_FULLSCREEN
                | View.SYSTEM_UI_FLAG_HIDE_NAVIGATION
                | View.SYSTEM_UI_FLAG_IMMERSIVE_STICKY
                | (immersive ? View.SYSTEM_UI_FLAG_FULLSCREEN : 0));
        }

        // The padding depends on the mode just entered, so ask for a pass
        // rather than waiting for the system's next one.
        window.getDecorView().requestApplyInsets();
    }
}
