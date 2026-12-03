package com.ogx.mobile.render;

import android.app.Activity;
import android.app.ActivityManager;
import android.graphics.Color;
import android.graphics.Typeface;
import android.graphics.drawable.GradientDrawable;
import android.os.Bundle;
import android.os.Build;
import android.os.PowerManager;
import android.os.Handler;
import android.os.Looper;
import android.view.Gravity;
import android.view.Surface;
import android.view.SurfaceHolder;
import android.view.SurfaceView;
import android.view.View;
import android.view.Window;
import android.view.WindowManager;
import android.widget.ArrayAdapter;
import android.widget.FrameLayout;
import android.widget.LinearLayout;
import android.widget.Spinner;
import android.widget.TextView;

import com.ogx.mobile.NativeBridge;

import java.util.Arrays;

/** Diagnostic surface for testing the real native Vulkan and OpenGL ES render paths. */
public final class RenderTestActivity extends Activity implements SurfaceHolder.Callback {
    private final Handler mainHandler = new Handler(Looper.getMainLooper());
    private SurfaceView surfaceView;
    private Spinner backendSpinner;
    private Spinner fpsSpinner;
    private Spinner resolutionSpinner;
    private Spinner dynamicResolutionSpinner;
    private TextView statusText;
    private TextView deviceText;
    private boolean surfaceAvailable;
    private boolean rendererStarted;
    private boolean activityResumed;
    private int lastWidth;
    private int lastHeight;

    private final Runnable statusPoller = new Runnable() {
        @Override
        public void run() {
            if (statusText != null) {
                String status = NativeBridge.getRendererStatus();
                statusText.setText(status);
                statusText.setTextColor(status.startsWith("ERROR") ? 0xFFFF8A8A
                        : status.startsWith("RUNNING") ? 0xFF8FE9C6 : 0xFFFFD58A);
            }
            updateDeviceHealth();
            if (rendererStarted) mainHandler.postDelayed(this, 500L);
        }
    };

    @Override
    protected void onCreate(Bundle savedInstanceState) {
        super.onCreate(savedInstanceState);
        requestWindowFeature(Window.FEATURE_NO_TITLE);
        getWindow().setStatusBarColor(Color.rgb(4, 9, 20));
        getWindow().setNavigationBarColor(Color.rgb(4, 9, 20));
        getWindow().addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON);
        setRequestedOrientation(android.content.pm.ActivityInfo.SCREEN_ORIENTATION_LANDSCAPE);

        FrameLayout root = new FrameLayout(this);
        root.setBackgroundColor(Color.rgb(4, 9, 20));
        surfaceView = new SurfaceView(this);
        surfaceView.getHolder().addCallback(this);
        root.addView(surfaceView, new FrameLayout.LayoutParams(
                FrameLayout.LayoutParams.MATCH_PARENT, FrameLayout.LayoutParams.MATCH_PARENT));

        LinearLayout overlay = new LinearLayout(this);
        overlay.setOrientation(LinearLayout.VERTICAL);
        overlay.setPadding(dp(14), dp(12), dp(14), dp(12));
        GradientDrawable overlayBackground = new GradientDrawable();
        overlayBackground.setColor(0xE9101C32);
        overlayBackground.setCornerRadius(dp(12));
        overlayBackground.setStroke(dp(1), 0x66518ED7);
        overlay.setBackground(overlayBackground);

        LinearLayout topRow = new LinearLayout(this);
        topRow.setGravity(Gravity.CENTER_VERTICAL);
        TextView title = makeText("OGX GRAPHICS TEST", 13, Color.WHITE, true);
        topRow.addView(title, new LinearLayout.LayoutParams(0, dp(28), 1f));
        TextView close = makeButton("BACK", false, this::finish);
        topRow.addView(close, new LinearLayout.LayoutParams(dp(68), dp(34)));
        overlay.addView(topRow);

        LinearLayout selectors = new LinearLayout(this);
        selectors.setGravity(Gravity.CENTER_VERTICAL);
        selectors.setOrientation(LinearLayout.HORIZONTAL);
        backendSpinner = makeSpinner(new String[]{"Auto Detect", "Vulkan", "OpenGL ES"},
                getIntent().getStringExtra("backend"), "Auto Detect");
        fpsSpinner = makeSpinner(new String[]{"15 FPS", "20 FPS", "25 FPS", "30 FPS", "60 FPS", "Native"},
                getIntent().getStringExtra("fps"), "30 FPS");
        resolutionSpinner = makeSpinner(new String[]{"520p (924 × 520)", "540p (960 × 540)",
                        "720p (1280 × 720)", "900p (1600 × 900)",
                        "1080p (1920 × 1080)", "1440p (2560 × 1440)",
                        "4K UHD (3840 × 2160)"},
                getIntent().getStringExtra("resolution"), "520p (924 × 520)");
        selectors.addView(makeText("BACKEND", 9, 0xFF9EB7D9, true),
                new LinearLayout.LayoutParams(dp(60), dp(42)));
        selectors.addView(backendSpinner, new LinearLayout.LayoutParams(dp(145), dp(42)));
        selectors.addView(makeText("FPS", 9, 0xFF9EB7D9, true),
                new LinearLayout.LayoutParams(dp(38), dp(42)));
        selectors.addView(fpsSpinner, new LinearLayout.LayoutParams(dp(90), dp(42)));
        selectors.addView(makeText("INTERNAL", 9, 0xFF9EB7D9, true),
                new LinearLayout.LayoutParams(dp(55), dp(42)));
        selectors.addView(resolutionSpinner, new LinearLayout.LayoutParams(dp(150), dp(42)));
        TextView restart = makeButton("RESTART", true, this::restartRenderer);
        LinearLayout.LayoutParams restartParams = new LinearLayout.LayoutParams(dp(86), dp(36));
        restartParams.leftMargin = dp(8);
        selectors.addView(restart, restartParams);
        overlay.addView(selectors);

        LinearLayout performanceOptions = new LinearLayout(this);
        performanceOptions.setGravity(Gravity.CENTER_VERTICAL);
        performanceOptions.setOrientation(LinearLayout.HORIZONTAL);
        performanceOptions.addView(makeText("DYNAMIC RESOLUTION", 9, 0xFF9EB7D9, true),
                new LinearLayout.LayoutParams(dp(128), dp(36)));
        dynamicResolutionSpinner = makeSpinner(new String[]{"DRS Off", "DRS On"},
                getIntent().getStringExtra("drs"), "DRS On");
        performanceOptions.addView(dynamicResolutionSpinner,
                new LinearLayout.LayoutParams(dp(112), dp(36)));
        overlay.addView(performanceOptions);

        statusText = makeText("WAITING | Open a renderer on this Android Surface.", 10,
                0xFFFFD58A, true);
        statusText.setMaxLines(3);
        statusText.setPadding(0, dp(5), 0, dp(2));
        overlay.addView(statusText);

        deviceText = makeText("Offscreen renderer diagnostics. This does not run Xbox games.",
                9, 0xFF9EB7D9, false);
        deviceText.setMaxLines(2);
        overlay.addView(deviceText);
        updateDeviceHealth();

        FrameLayout.LayoutParams overlayParams = new FrameLayout.LayoutParams(
                FrameLayout.LayoutParams.WRAP_CONTENT, FrameLayout.LayoutParams.WRAP_CONTENT,
                Gravity.TOP | Gravity.START);
        overlayParams.leftMargin = dp(12);
        overlayParams.topMargin = dp(12);
        root.addView(overlay, overlayParams);

        setContentView(root);
    }

    private Spinner makeSpinner(String[] values, String preferred, String fallback) {
        Spinner spinner = new Spinner(this);
        ArrayAdapter<String> adapter = new ArrayAdapter<>(this,
                android.R.layout.simple_spinner_item, Arrays.asList(values));
        adapter.setDropDownViewResource(android.R.layout.simple_spinner_dropdown_item);
        spinner.setAdapter(adapter);
        String selection = preferred == null ? fallback : preferred;
        int index = Arrays.asList(values).indexOf(selection);
        spinner.setSelection(Math.max(0, index));
        spinner.setBackground(roundRect(0xFF152845, dp(8), 0x66518ED7));
        return spinner;
    }

    private TextView makeButton(String label, boolean primary, Runnable action) {
        TextView button = makeText(label, 9, Color.WHITE, true);
        button.setGravity(Gravity.CENTER);
        button.setPadding(dp(9), dp(7), dp(9), dp(7));
        button.setBackground(primary
                ? new GradientDrawable(GradientDrawable.Orientation.LEFT_RIGHT,
                    new int[]{0xFF287FD8, 0xFF3158B6})
                : roundRect(0xFF1B3154, dp(8), 0x66518ED7));
        button.setOnClickListener(v -> action.run());
        return button;
    }

    private TextView makeText(String value, int size, int color, boolean bold) {
        TextView view = new TextView(this);
        view.setText(value);
        view.setTextSize(size);
        view.setTextColor(color);
        view.setTypeface(Typeface.create(bold ? "sans-serif-medium" : "sans-serif",
                bold ? Typeface.BOLD : Typeface.NORMAL));
        view.setGravity(Gravity.CENTER_VERTICAL);
        return view;
    }

    private GradientDrawable roundRect(int color, int radius, int stroke) {
        GradientDrawable drawable = new GradientDrawable();
        drawable.setColor(color);
        drawable.setCornerRadius(radius);
        if (stroke != 0) drawable.setStroke(dp(1), stroke);
        return drawable;
    }

    private int dp(int value) {
        return Math.round(value * getResources().getDisplayMetrics().density);
    }

    private int readFpsLimit() {
        String value = String.valueOf(fpsSpinner.getSelectedItem());
        if (value.equalsIgnoreCase("Native")) return 60;
        try {
            return Integer.parseInt(value.split(" ")[0]);
        } catch (Exception ignored) {
            return 30;
        }
    }

    private String readBackend() {
        String value = String.valueOf(backendSpinner.getSelectedItem());
        if (value.equalsIgnoreCase("OpenGL ES")) return "OPENGL_ES";
        if (value.equalsIgnoreCase("Vulkan")) return "VULKAN";
        return "AUTO";
    }

    private int[] readInternalResolution() {
        String selected = String.valueOf(resolutionSpinner.getSelectedItem());
        switch (selected) {
            case "540p (960 × 540)": return new int[]{960, 540};
            case "720p (1280 × 720)": return new int[]{1280, 720};
            case "900p (1600 × 900)": return new int[]{1600, 900};
            case "1080p (1920 × 1080)": return new int[]{1920, 1080};
            case "1440p (2560 × 1440)": return new int[]{2560, 1440};
            case "4K UHD (3840 × 2160)": return new int[]{3840, 2160};
            case "520p (924 × 520)":
            default: return new int[]{924, 520};
        }
    }

    private boolean isDynamicResolutionEnabled() {
        return dynamicResolutionSpinner != null
                && "DRS On".equals(String.valueOf(dynamicResolutionSpinner.getSelectedItem()));
    }

    private long estimateGpuMemoryBudgetBytes() {
        ActivityManager manager = (ActivityManager) getSystemService(ACTIVITY_SERVICE);
        if (manager == null) return 64L * 1024L * 1024L;
        // Conservative OGX-owned allocation ceiling, not a reading of physical VRAM.
        long budgetMb = Math.max(32L, Math.min(128L, manager.getMemoryClass() / 4L));
        if (manager.isLowRamDevice()) budgetMb = Math.min(budgetMb, 48L);
        return budgetMb * 1024L * 1024L;
    }

    private void updateDeviceHealth() {
        if (deviceText == null) return;
        ActivityManager manager = (ActivityManager) getSystemService(ACTIVITY_SERVICE);
        ActivityManager.MemoryInfo memoryInfo = new ActivityManager.MemoryInfo();
        if (manager != null) manager.getMemoryInfo(memoryInfo);
        String thermal = "unavailable";
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.Q) {
            PowerManager powerManager = (PowerManager) getSystemService(POWER_SERVICE);
            if (powerManager != null) {
                switch (powerManager.getCurrentThermalStatus()) {
                    case PowerManager.THERMAL_STATUS_NONE: thermal = "normal"; break;
                    case PowerManager.THERMAL_STATUS_LIGHT: thermal = "light"; break;
                    case PowerManager.THERMAL_STATUS_MODERATE: thermal = "moderate"; break;
                    case PowerManager.THERMAL_STATUS_SEVERE: thermal = "severe"; break;
                    case PowerManager.THERMAL_STATUS_CRITICAL: thermal = "critical"; break;
                    case PowerManager.THERMAL_STATUS_EMERGENCY: thermal = "emergency"; break;
                    case PowerManager.THERMAL_STATUS_SHUTDOWN: thermal = "shutdown"; break;
                    default: thermal = "unknown"; break;
                }
            }
        }
        long availableMb = memoryInfo.availMem / (1024L * 1024L);
        long budgetMb = estimateGpuMemoryBudgetBytes() / (1024L * 1024L);
        deviceText.setText("Android available RAM: " + availableMb + " MiB  |  Thermal: " + thermal
                + "  |  OGX allocation ceiling: " + budgetMb + " MiB (estimated policy, not VRAM telemetry)");
    }

    private void startRenderer() {
        if (!surfaceAvailable || !activityResumed || rendererStarted) return;
        Surface surface = surfaceView.getHolder().getSurface();
        if (surface == null || !surface.isValid()) {
            statusText.setText("WAITING | Android Surface is not ready yet.");
            return;
        }
        int[] internalResolution = readInternalResolution();
        String result = NativeBridge.startRenderer(surface, getAssets(), readBackend(),
                readFpsLimit(), internalResolution[0], internalResolution[1],
                getCacheDir().getAbsolutePath(), isDynamicResolutionEnabled(),
                estimateGpuMemoryBudgetBytes());
        statusText.setText(result);
        rendererStarted = result.startsWith("STARTED");
        if (rendererStarted) {
            mainHandler.removeCallbacks(statusPoller);
            mainHandler.post(statusPoller);
        }
    }

    private void stopRenderer() {
        mainHandler.removeCallbacks(statusPoller);
        if (rendererStarted) NativeBridge.stopRenderer();
        rendererStarted = false;
    }

    private void restartRenderer() {
        stopRenderer();
        if (surfaceAvailable && activityResumed) {
            mainHandler.postDelayed(this::startRenderer, 120L);
        }
    }

    @Override
    public void surfaceCreated(SurfaceHolder holder) {
        surfaceAvailable = true;
    }

    @Override
    public void surfaceChanged(SurfaceHolder holder, int format, int width, int height) {
        boolean sizeChanged = width != lastWidth || height != lastHeight;
        lastWidth = width;
        lastHeight = height;
        if (sizeChanged && rendererStarted) stopRenderer();
        startRenderer();
    }

    @Override
    public void surfaceDestroyed(SurfaceHolder holder) {
        surfaceAvailable = false;
        stopRenderer();
    }

    @Override
    protected void onResume() {
        super.onResume();
        activityResumed = true;
        if (surfaceAvailable) mainHandler.post(this::startRenderer);
    }

    @Override
    protected void onPause() {
        activityResumed = false;
        stopRenderer();
        super.onPause();
    }

    @Override
    protected void onDestroy() {
        stopRenderer();
        getWindow().clearFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON);
        super.onDestroy();
    }
}
