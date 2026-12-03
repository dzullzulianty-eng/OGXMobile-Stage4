package com.ogx.mobile;

import android.app.Activity;
import android.app.ActivityManager;
import android.app.AlertDialog;
import android.content.Intent;
import android.content.pm.ConfigurationInfo;
import android.content.pm.FeatureInfo;
import android.content.pm.PackageManager;
import android.database.Cursor;
import android.graphics.Canvas;
import android.graphics.Color;
import android.graphics.LinearGradient;
import android.graphics.Paint;
import android.graphics.RadialGradient;
import android.graphics.Shader;
import android.graphics.Typeface;
import android.graphics.drawable.GradientDrawable;
import android.net.Uri;
import android.os.Build;
import android.os.ParcelFileDescriptor;
import android.os.Bundle;
import android.os.SystemClock;
import android.provider.OpenableColumns;
import android.view.Gravity;
import android.view.View;
import android.view.Window;
import android.view.WindowManager;
import android.widget.ArrayAdapter;
import android.widget.FrameLayout;
import android.widget.HorizontalScrollView;
import android.widget.LinearLayout;
import android.widget.ScrollView;
import android.widget.Spinner;
import android.widget.TextView;
import android.widget.Toast;

import com.ogx.mobile.render.RenderTestActivity;

import org.json.JSONArray;
import org.json.JSONException;
import org.json.JSONObject;

import java.io.ByteArrayOutputStream;
import java.io.File;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.io.InterruptedIOException;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.List;
import java.util.Locale;
import java.util.concurrent.ExecutorService;
import java.util.concurrent.Executors;

/**
 * OGX Mobile Android shell. Stage 4E adds a staged dispatcher/thread HLE model, explicit 32-bit page-table walker and same-CPL exception delivery while preserving Stage 4A-4D.
 * Retail Xbox gameplay is not yet available because the full kernel, NV2A graphics and MCPX audio are incomplete.
 */
public class MainActivity extends Activity {
    private static final int REQUEST_IMPORT_GAME = 4101;
    private static final String PREFS = "ogx_mobile_settings";
    private static final String PREF_GAMES = "library_json";
    private static final long MAX_SEEKABLE_CACHE_BYTES = 16L * 1024L * 1024L * 1024L;
    private static final long CACHE_FREE_SPACE_RESERVE = 64L * 1024L * 1024L;

    private static final int BG = Color.rgb(7, 13, 29);
    private static final int PANEL = Color.rgb(15, 27, 52);
    private static final int PANEL_ALT = Color.rgb(19, 38, 72);
    private static final int TEXT = Color.rgb(239, 245, 255);
    private static final int MUTED = Color.rgb(151, 173, 207);
    private static final int BLUE = Color.rgb(57, 151, 255);
    private static final int CYAN = Color.rgb(75, 214, 239);

    private final ArrayList<GameEntry> games = new ArrayList<>();
    private final ExecutorService worker = Executors.newSingleThreadExecutor();

    private FrameLayout root;
    private AuroraBackgroundView backgroundView;
    private LinearLayout screenContent;
    private LinearLayout navBar;
    private ScrollView screenScroll;
    private TextView hardwareInfoText;
    private TextView engineStatusText;
    private String activeTab = "HOME";
    private String hardwareReport = "Checking Android graphics capabilities…";
    private String vulkanReport = "Checking Vulkan devices…";
    private volatile boolean activityDestroyed;

    @Override
    protected void onCreate(Bundle savedInstanceState) {
        super.onCreate(savedInstanceState);
        requestWindowFeature(Window.FEATURE_NO_TITLE);
        getWindow().setStatusBarColor(Color.rgb(5, 10, 23));
        getWindow().setNavigationBarColor(Color.rgb(5, 10, 23));
        getWindow().setFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON,
                WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON);
        setRequestedOrientation(android.content.pm.ActivityInfo.SCREEN_ORIENTATION_LANDSCAPE);

        loadGames();
        buildShell();
        showDashboard();
        refreshHardwareInfo();
    }

    private void buildShell() {
        root = new FrameLayout(this);
        backgroundView = new AuroraBackgroundView(this);
        root.addView(backgroundView, new FrameLayout.LayoutParams(
                FrameLayout.LayoutParams.MATCH_PARENT, FrameLayout.LayoutParams.MATCH_PARENT));

        LinearLayout shell = new LinearLayout(this);
        shell.setOrientation(LinearLayout.VERTICAL);
        shell.setPadding(dp(20), dp(12), dp(20), dp(12));
        root.addView(shell, new FrameLayout.LayoutParams(
                FrameLayout.LayoutParams.MATCH_PARENT, FrameLayout.LayoutParams.MATCH_PARENT));

        shell.addView(buildHeader(), new LinearLayout.LayoutParams(
                LinearLayout.LayoutParams.MATCH_PARENT, dp(54)));

        navBar = new LinearLayout(this);
        navBar.setOrientation(LinearLayout.HORIZONTAL);
        navBar.setGravity(Gravity.CENTER_VERTICAL);
        navBar.setPadding(0, dp(5), 0, dp(9));
        shell.addView(navBar, new LinearLayout.LayoutParams(
                LinearLayout.LayoutParams.MATCH_PARENT, dp(48)));
        refreshNavigation();

        View divider = new View(this);
        divider.setBackgroundColor(0x445D8AC2);
        shell.addView(divider, new LinearLayout.LayoutParams(
                LinearLayout.LayoutParams.MATCH_PARENT, dp(1)));

        screenScroll = new ScrollView(this);
        screenScroll.setFillViewport(true);
        screenScroll.setClipToPadding(false);
        screenScroll.setVerticalScrollBarEnabled(false);
        screenContent = new LinearLayout(this);
        screenContent.setOrientation(LinearLayout.VERTICAL);
        screenContent.setPadding(0, dp(14), 0, dp(28));
        screenScroll.addView(screenContent, new ScrollView.LayoutParams(
                ScrollView.LayoutParams.MATCH_PARENT, ScrollView.LayoutParams.WRAP_CONTENT));
        shell.addView(screenScroll, new LinearLayout.LayoutParams(
                LinearLayout.LayoutParams.MATCH_PARENT, 0, 1f));

        setContentView(root);
    }

    private View buildHeader() {
        LinearLayout header = new LinearLayout(this);
        header.setOrientation(LinearLayout.HORIZONTAL);
        header.setGravity(Gravity.CENTER_VERTICAL);

        TextView logo = new TextView(this);
        logo.setText("OGX");
        logo.setTextColor(Color.WHITE);
        logo.setTextSize(25);
        logo.setTypeface(Typeface.create("sans-serif-black", Typeface.BOLD));
        logo.setLetterSpacing(0.08f);
        GradientDrawable logoBg = new GradientDrawable(
                GradientDrawable.Orientation.TL_BR,
                new int[]{Color.rgb(37, 132, 255), Color.rgb(26, 67, 154)});
        logoBg.setCornerRadius(dp(12));
        logo.setBackground(logoBg);
        logo.setGravity(Gravity.CENTER);
        header.addView(logo, new LinearLayout.LayoutParams(dp(62), dp(42)));

        LinearLayout brandText = new LinearLayout(this);
        brandText.setOrientation(LinearLayout.VERTICAL);
        brandText.setPadding(dp(11), 0, 0, 0);
        TextView name = text("OGX MOBILE", 16, TEXT, true);
        name.setLetterSpacing(0.12f);
        TextView subtitle = text("ORIGINAL XBOX EMULATOR", 9, MUTED, true);
        subtitle.setLetterSpacing(0.14f);
        brandText.addView(name);
        brandText.addView(subtitle);
        header.addView(brandText, new LinearLayout.LayoutParams(0,
                LinearLayout.LayoutParams.WRAP_CONTENT, 1f));

        TextView stage = pill("STAGE 04E  •  KERNEL / THREADS / MEMORY", 0x333D91E8, CYAN);
        header.addView(stage, new LinearLayout.LayoutParams(
                LinearLayout.LayoutParams.WRAP_CONTENT, dp(30)));
        return header;
    }

    private void refreshNavigation() {
        navBar.removeAllViews();
        addNavButton("HOME", "HOME");
        addNavButton("LIBRARY", "LIBRARY");
        addNavButton("SETTINGS", "SETTINGS");
        addNavButton("ABOUT", "ABOUT");
    }

    private void addNavButton(String label, String tab) {
        TextView button = new TextView(this);
        button.setText(label);
        button.setTextSize(11);
        button.setTypeface(Typeface.create("sans-serif-medium", Typeface.BOLD));
        button.setGravity(Gravity.CENTER);
        button.setLetterSpacing(0.10f);
        boolean selected = activeTab.equals(tab);
        button.setTextColor(selected ? Color.WHITE : MUTED);
        GradientDrawable bg = new GradientDrawable();
        bg.setColor(selected ? 0x553B91EB : 0x00111D33);
        bg.setCornerRadius(dp(9));
        if (selected) bg.setStroke(dp(1), 0x8854A8FF);
        button.setBackground(bg);
        button.setOnClickListener(v -> showTab(tab));
        LinearLayout.LayoutParams lp = new LinearLayout.LayoutParams(0,
                LinearLayout.LayoutParams.MATCH_PARENT, 1f);
        lp.setMargins(0, 0, dp(7), 0);
        navBar.addView(button, lp);
    }

    private void showTab(String tab) {
        activeTab = tab;
        refreshNavigation();
        screenScroll.smoothScrollTo(0, 0);
        switch (tab) {
            case "LIBRARY": showLibrary(); break;
            case "SETTINGS": showSettings(); break;
            case "ABOUT": showAbout(); break;
            default: showDashboard(); break;
        }
    }

    private void showDashboard() {
        screenContent.removeAllViews();
        hardwareInfoText = null;
        addText(screenContent, "WELCOME TO YOUR CONSOLE", 10, CYAN, true);
        addGap(screenContent, 5);
        addText(screenContent, "Your Original Xbox library.", 25, TEXT, true);
        addText(screenContent,
                "A native Android foundation built for ARM64, Mali and Adreno devices.",
                12, MUTED, false);
        addGap(screenContent, 14);

        LinearLayout hero = panel();
        hero.setOrientation(LinearLayout.HORIZONTAL);
        hero.setPadding(dp(18), dp(16), dp(18), dp(16));
        LinearLayout heroLeft = new LinearLayout(this);
        heroLeft.setOrientation(LinearLayout.VERTICAL);
        TextView eyebrow = text("OGX MOBILE  /  DASHBOARD", 10, CYAN, true);
        eyebrow.setLetterSpacing(0.12f);
        heroLeft.addView(eyebrow);
        addGap(heroLeft, 6);
        heroLeft.addView(text("Bring your Xbox library together.", 18, TEXT, true));
        addGap(heroLeft, 4);
        heroLeft.addView(text("Import a game image or XBE file to add it to the library.",
                11, MUTED, false));
        addGap(heroLeft, 13);
        LinearLayout actions = new LinearLayout(this);
        actions.setOrientation(LinearLayout.HORIZONTAL);
        actions.addView(actionButton("IMPORT GAME", true, this::launchGamePicker));
        View actionGap = new View(this);
        actions.addView(actionGap, new LinearLayout.LayoutParams(dp(9), 1));
        actions.addView(actionButton("OPEN LIBRARY", false, () -> showTab("LIBRARY")));
        heroLeft.addView(actions);
        hero.addView(heroLeft, new LinearLayout.LayoutParams(0,
                LinearLayout.LayoutParams.WRAP_CONTENT, 1f));

        LinearLayout heroRight = new LinearLayout(this);
        heroRight.setOrientation(LinearLayout.VERTICAL);
        heroRight.setGravity(Gravity.CENTER);
        TextView big = text("XBOX", 28, Color.WHITE, true);
        big.setLetterSpacing(0.18f);
        TextView small = text("ORIGINAL  •  2001", 9, CYAN, true);
        small.setLetterSpacing(0.16f);
        heroRight.addView(big);
        heroRight.addView(small);
        GradientDrawable badgeBg = new GradientDrawable(GradientDrawable.Orientation.TL_BR,
                new int[]{0x55458BEE, 0x22204D91});
        badgeBg.setCornerRadius(dp(18));
        heroRight.setBackground(badgeBg);
        LinearLayout.LayoutParams rightParams = new LinearLayout.LayoutParams(dp(138),
                LinearLayout.LayoutParams.MATCH_PARENT);
        rightParams.setMargins(dp(12), 0, 0, 0);
        hero.addView(heroRight, rightParams);
        screenContent.addView(hero, matchWrap());

        addGap(screenContent, 14);
        addText(screenContent, "QUICK STATUS", 10, MUTED, true);
        addGap(screenContent, 8);
        LinearLayout metrics = new LinearLayout(this);
        metrics.setOrientation(LinearLayout.HORIZONTAL);
        metrics.addView(metricCard("LIBRARY", String.valueOf(games.size()), "games added"),
                new LinearLayout.LayoutParams(0, dp(76), 1f));
        metrics.addView(horizontalGap(8), new LinearLayout.LayoutParams(dp(8), 1));
        metrics.addView(metricCard("TARGET", "30 FPS", "performance goal"),
                new LinearLayout.LayoutParams(0, dp(76), 1f));
        metrics.addView(horizontalGap(8), new LinearLayout.LayoutParams(dp(8), 1));
        metrics.addView(metricCard("NATIVE", "ARM64", "C++20 bridge"),
                new LinearLayout.LayoutParams(0, dp(76), 1f));
        screenContent.addView(metrics, matchWrap());

        addGap(screenContent, 17);
        LinearLayout section = new LinearLayout(this);
        section.setGravity(Gravity.CENTER_VERTICAL);
        section.addView(text("RECENTLY ADDED", 11, TEXT, true),
                new LinearLayout.LayoutParams(0, dp(28), 1f));
        section.addView(actionButton("VIEW ALL", false, () -> showTab("LIBRARY")));
        screenContent.addView(section, matchWrap());
        addGap(screenContent, 7);

        HorizontalScrollView gamesStrip = new HorizontalScrollView(this);
        gamesStrip.setHorizontalScrollBarEnabled(false);
        LinearLayout tiles = new LinearLayout(this);
        tiles.setOrientation(LinearLayout.HORIZONTAL);
        if (games.isEmpty()) {
            tiles.addView(gameTile("YOUR LIBRARY", "No games imported", "ADD A GAME",
                    () -> launchGamePicker(), 0));
            tiles.addView(gameTile("GRAPHICS", "Check device support", "OPEN SETTINGS",
                    () -> showTab("SETTINGS"), 1));
            tiles.addView(gameTile("EMULATOR", "Foundation in progress", "VIEW STATUS",
                    () -> showTab("ABOUT"), 2));
        } else {
            int count = Math.min(games.size(), 8);
            for (int i = games.size() - 1; i >= games.size() - count; i--) {
                GameEntry entry = games.get(i);
                tiles.addView(gameTile(entry.name, entry.formatLabel(), "VIEW DETAILS",
                        () -> showGameDetails(entry), i));
            }
        }
        gamesStrip.addView(tiles);
        screenContent.addView(gamesStrip, matchWrap());

        addGap(screenContent, 15);
        engineStatusText = text("ENGINE STATUS  •  STAGE 4C: READ-ONLY ORIGINAL XBOX ISO/XISO + XDVDFS MOUNT, DEFAULT.XBE DISCOVERY, BOUNDED XBE BOOTSTRAP DIAGNOSTIC. RETAIL GAMEPLAY STILL NEEDS FULL KERNEL, NV2A GPU AND MCPX AUDIO.",
                10, MUTED, false);
        engineStatusText.setPadding(dp(12), dp(10), dp(12), dp(10));
        engineStatusText.setBackground(roundRect(0x55314F7C, dp(9), 0x334C78B8));
        screenContent.addView(engineStatusText, matchWrap());
    }

    private void showLibrary() {
        screenContent.removeAllViews();
        hardwareInfoText = null;
        addText(screenContent, "GAME LIBRARY", 25, TEXT, true);
        addText(screenContent, "Your imported game files are stored as Android document references.",
                12, MUTED, false);
        addGap(screenContent, 13);
        LinearLayout toolbar = new LinearLayout(this);
        toolbar.setGravity(Gravity.CENTER_VERTICAL);
        toolbar.addView(text(games.size() + " ITEM(S)", 10, CYAN, true),
                new LinearLayout.LayoutParams(0, dp(38), 1f));
        toolbar.addView(actionButton("IMPORT GAME", true, this::launchGamePicker));
        toolbar.addView(horizontalGap(8), new LinearLayout.LayoutParams(dp(8), 1));
        toolbar.addView(actionButton("RESCAN", false, this::rescanLibrary));
        screenContent.addView(toolbar, matchWrap());
        addGap(screenContent, 10);

        if (games.isEmpty()) {
            LinearLayout empty = panel();
            empty.setOrientation(LinearLayout.VERTICAL);
            empty.setGravity(Gravity.CENTER);
            empty.setPadding(dp(20), dp(28), dp(20), dp(28));
            TextView icon = text("＋", 36, CYAN, true);
            empty.addView(icon);
            addGap(empty, 5);
            empty.addView(text("YOUR LIBRARY IS EMPTY", 14, TEXT, true));
            addGap(empty, 4);
            empty.addView(text("Select an .iso, .xiso or .xbe file to add it here.",
                    11, MUTED, false));
            addGap(empty, 12);
            empty.addView(actionButton("CHOOSE GAME FILE", true, this::launchGamePicker));
            screenContent.addView(empty, matchWrap());
            return;
        }

        for (int i = games.size() - 1; i >= 0; i--) {
            GameEntry entry = games.get(i);
            LinearLayout row = panel();
            row.setOrientation(LinearLayout.HORIZONTAL);
            row.setGravity(Gravity.CENTER_VERTICAL);
            row.setPadding(dp(12), dp(10), dp(12), dp(10));

            LinearLayout cover = new LinearLayout(this);
            cover.setGravity(Gravity.CENTER);
            cover.setOrientation(LinearLayout.VERTICAL);
            cover.setBackground(roundRect(i % 2 == 0 ? 0xFF174A83 : 0xFF263C78,
                    dp(10), 0x665C9AE7));
            TextView coverText = text("X", 25, Color.WHITE, true);
            coverText.setLetterSpacing(0.08f);
            cover.addView(coverText);
            row.addView(cover, new LinearLayout.LayoutParams(dp(52), dp(52)));

            LinearLayout info = new LinearLayout(this);
            info.setOrientation(LinearLayout.VERTICAL);
            info.setPadding(dp(11), 0, dp(7), 0);
            TextView title = text(entry.name, 13, TEXT, true);
            title.setMaxLines(1);
            title.setEllipsize(android.text.TextUtils.TruncateAt.END);
            info.addView(title);
            info.addView(text(entry.formatLabel() + "  •  " + formatBytes(entry.size),
                    10, MUTED, false));
            info.addView(text("COMPATIBILITY: NOT TESTED  |  CURRENT BUILD DOES NOT RUN GAMES",
                    9, CYAN, true));
            row.addView(info, new LinearLayout.LayoutParams(0,
                    LinearLayout.LayoutParams.WRAP_CONTENT, 1f));
            row.addView(actionButton("DETAILS", false, () -> showGameDetails(entry)));
            LinearLayout.LayoutParams rowParams = matchWrap();
            rowParams.bottomMargin = dp(8);
            screenContent.addView(row, rowParams);
        }
    }

    private void showSettings() {
        screenContent.removeAllViews();
        addText(screenContent, "SYSTEM SETTINGS", 25, TEXT, true);
        addText(screenContent, "Configure the native graphics renderer and inspect the graphics and experimental CPU cores.",
                12, MUTED, false);
        addGap(screenContent, 13);

        LinearLayout graphics = panel();
        graphics.setOrientation(LinearLayout.VERTICAL);
        graphics.setPadding(dp(15), dp(14), dp(15), dp(14));
        graphics.addView(text("GRAPHICS", 12, CYAN, true));
        addGap(graphics, 10);

        Spinner backendSpinner = settingSpinner(new String[]{"Auto Detect", "Vulkan", "OpenGL ES"},
                "backend", "Auto Detect");
        addSetting(graphics, "Graphics backend", backendSpinner,
                "Vulkan is selected only when a compatible device and driver are available.");

        Spinner resolutionSpinner = settingSpinner(new String[]{
                "520p (924 × 520)", "540p (960 × 540)", "720p (1280 × 720)",
                "900p (1600 × 900)", "1080p (1920 × 1080)",
                "1440p (2560 × 1440)", "4K UHD (3840 × 2160)"},
                "resolution", "520p (924 × 520)");
        addSetting(graphics, "Internal resolution", resolutionSpinner,
                "The native renderer draws to an offscreen target at this resolution, then scales it to the display. 520p is recommended on 4 GB devices; 4K needs substantially more GPU memory.");

        Spinner fpsSpinner = settingSpinner(new String[]{"15 FPS", "20 FPS", "25 FPS", "30 FPS", "60 FPS", "Native"},
                "fps", "30 FPS");
        addSetting(graphics, "Frame limiter", fpsSpinner,
                "Limits the diagnostic renderer loop; actual presentation timing remains driver/display dependent.");

        Spinner profileSpinner = settingSpinner(new String[]{"Low End", "Balanced", "High", "Ultra"},
                "profile", "Low End");
        addSetting(graphics, "Performance profile", profileSpinner,
                "Low End is the suggested initial profile for 4 GB RAM devices.");

        addGap(graphics, 10);
        graphics.addView(actionButton("SAVE GRAPHICS SETTINGS", true, () -> {
            getPreferences(MODE_PRIVATE).edit()
                    .putString("backend", String.valueOf(backendSpinner.getSelectedItem()))
                    .putString("resolution", String.valueOf(resolutionSpinner.getSelectedItem()))
                    .putString("fps", String.valueOf(fpsSpinner.getSelectedItem()))
                    .putString("profile", String.valueOf(profileSpinner.getSelectedItem()))
                    .apply();
            toast("Graphics settings saved.");
        }));
        addGap(graphics, 8);
        graphics.addView(actionButton("RUN NATIVE GRAPHICS TEST", false, () -> {
            String backend = String.valueOf(backendSpinner.getSelectedItem());
            String fps = String.valueOf(fpsSpinner.getSelectedItem());
            getPreferences(MODE_PRIVATE).edit()
                    .putString("backend", backend)
                    .putString("resolution", String.valueOf(resolutionSpinner.getSelectedItem()))
                    .putString("fps", fps)
                    .putString("profile", String.valueOf(profileSpinner.getSelectedItem()))
                    .apply();
            launchRenderTest(backend, fps, String.valueOf(resolutionSpinner.getSelectedItem()));
        }));
        screenContent.addView(graphics, matchWrap());

        addGap(screenContent, 12);
        LinearLayout system = panel();
        system.setOrientation(LinearLayout.VERTICAL);
        system.setPadding(dp(15), dp(14), dp(15), dp(14));
        system.addView(text("DEVICE & GRAPHICS CAPABILITIES", 12, CYAN, true));
        addGap(system, 8);
        hardwareInfoText = text(hardwareReport, 10, TEXT, false);
        hardwareInfoText.setLineSpacing(dp(3), 1f);
        system.addView(hardwareInfoText, matchWrap());
        addGap(system, 9);
        system.addView(actionButton("REFRESH DEVICE INFO", false, this::refreshHardwareInfo));
        addGap(system, 10);
        system.addView(text("VULKAN DEVICE QUERY", 10, MUTED, true));
        TextView vkInfo = text(vulkanReport, 10, TEXT, false);
        vkInfo.setLineSpacing(dp(3), 1f);
        system.addView(vkInfo, matchWrap());
        addGap(system, 8);
        system.addView(actionButton("RUN NATIVE SELF-TEST", false, () -> {
            boolean passed = NativeBridge.runSelfTest();
            new AlertDialog.Builder(this)
                    .setTitle("Native bridge self-test")
                    .setMessage(passed
                            ? "PASS: ARM64 native library loaded and returned a 64-bit result.\n\nThis does not test Xbox CPU/GPU emulation."
                            : "FAILED: native library was not loaded or the native check failed.")
                    .setPositiveButton("OK", null)
                    .show();
        }));
        screenContent.addView(system, matchWrap());

        addGap(screenContent, 12);
        LinearLayout cpuPanel = panel();
        cpuPanel.setOrientation(LinearLayout.VERTICAL);
        cpuPanel.setPadding(dp(15), dp(14), dp(15), dp(14));
        cpuPanel.addView(text("EXPERIMENTAL X86-32 CPU CORE", 12, CYAN, true));
        addGap(cpuPanel, 8);
        cpuPanel.addView(text(NativeBridge.getCpuCoreInfo(), 10, TEXT, false));
        addGap(cpuPanel, 8);
        cpuPanel.addView(text("Experimental x86-32 interpreter with deterministic Binary80 x87, bounded MMX/SSE1, MXCSR arithmetic, and Stage 3N FXSAVE/FXRSTOR state support. Stage 4A adds the bounded XBE parser/mapper; Stage 4B adds ordinal thunk resolution and a limited kernel HLE call gate; Stage 4C adds read-only ISO/XISO XDVDFS mounting and lazy default.xbe reads; Stage 4D enforces section-derived 4 KiB page permissions, bounded RW/NX kernel allocations and cooperative saved CPU contexts. Stage 4E adds bounded event/semaphore/mutant dispatcher objects, staged guest thread creation/termination, a separate non-PAE page-table model and limited same-CPL IDT delivery. Transparent CPU paging, full Xbox ABI/kernel behavior, NV2A graphics, MCPX audio and retail-game execution remain unavailable.",
                10, MUTED, false));
        addGap(cpuPanel, 10);
        cpuPanel.addView(actionButton("RUN X86 INTERPRETER SELF-TEST", true, () -> {
            String result = NativeBridge.runCpuCoreSelfTest();
            new AlertDialog.Builder(this)
                    .setTitle("x86 interpreter self-test")
                    .setMessage(result)
                    .setPositiveButton("OK", null)
                    .show();
        }));
        addGap(cpuPanel, 8);
        cpuPanel.addView(actionButton("RUN EXTENDED INTEGER SELF-TEST", false, () -> {
            String result = NativeBridge.runCpuExtendedSelfTest();
            new AlertDialog.Builder(this)
                    .setTitle("x86 extended integer self-test")
                    .setMessage(result)
                    .setPositiveButton("OK", null)
                    .show();
        }));
        addGap(cpuPanel, 8);
        cpuPanel.addView(actionButton("RUN STRING / REP SELF-TEST", false, () -> {
            String result = NativeBridge.runCpuStringSelfTest();
            new AlertDialog.Builder(this)
                    .setTitle("x86 string / REP self-test")
                    .setMessage(result)
                    .setPositiveButton("OK", null)
                    .show();
        }));
        addGap(cpuPanel, 8);
        cpuPanel.addView(actionButton("RUN BIT / CONDITIONAL SELF-TEST", false, () -> {
            String result = NativeBridge.runCpuBitOpsSelfTest();
            new AlertDialog.Builder(this)
                    .setTitle("x86 Stage 3D self-test")
                    .setMessage(result)
                    .setPositiveButton("OK", null)
                    .show();
        }));
        addGap(cpuPanel, 8);
        cpuPanel.addView(actionButton("RUN X87 FPU SELF-TEST", false, () -> {
            String result = NativeBridge.runCpuX87SelfTest();
            new AlertDialog.Builder(this)
                    .setTitle("x87 FPU self-test")
                    .setMessage(result)
                    .setPositiveButton("OK", null)
                    .show();
        }));
        addGap(cpuPanel, 8);
        cpuPanel.addView(actionButton("RUN STAGE 3J ARM64 JIT TEST", true, () -> {
            String result = NativeBridge.runStage3JSelfTest();
            new AlertDialog.Builder(this)
                    .setTitle("Stage 3J ARM64 JIT self-test")
                    .setMessage(result)
                    .setPositiveButton("OK", null)
                    .show();
        }));
        addGap(cpuPanel, 8);
        cpuPanel.addView(actionButton("RUN STAGE 3K JIT EXPANSION TEST", true, () -> {
            String result = NativeBridge.runStage3KSelfTest();
            new AlertDialog.Builder(this)
                    .setTitle("Stage 3K ARM64 JIT expansion self-test")
                    .setMessage(result)
                    .setPositiveButton("OK", null)
                    .show();
        }));
        addGap(cpuPanel, 8);
        cpuPanel.addView(actionButton("RUN STAGE 3L MMX / SSE1 TEST", true, () -> {
            String result = NativeBridge.runStage3LSimdSelfTest();
            new AlertDialog.Builder(this)
                    .setTitle("Stage 3L MMX / SSE1 self-test")
                    .setMessage(result)
                    .setPositiveButton("OK", null)
                    .show();
        }));
        addGap(cpuPanel, 8);
        cpuPanel.addView(actionButton("RUN STAGE 3M SSE / MXCSR TEST", true, () -> {
            String result = NativeBridge.runStage3MSseFloatSelfTest();
            new AlertDialog.Builder(this)
                    .setTitle("Stage 3M SSE / MXCSR self-test")
                    .setMessage(result)
                    .setPositiveButton("OK", null)
                    .show();
        }));
        addGap(cpuPanel, 8);
        cpuPanel.addView(actionButton("RUN STAGE 3N FXSAVE / FXRSTOR TEST", true, () -> {
            String result = NativeBridge.runStage3NSimdStateSelfTest();
            new AlertDialog.Builder(this)
                    .setTitle("Stage 3N SIMD state self-test")
                    .setMessage(result)
                    .setPositiveButton("OK", null)
                    .show();
        }));
        addGap(cpuPanel, 8);
        cpuPanel.addView(actionButton("RUN STAGE 4A XBE LOADER TEST", true, () -> {
            String result = NativeBridge.runStage4AXbeSelfTest();
            new AlertDialog.Builder(this)
                    .setTitle("Stage 4A XBE loader self-test")
                    .setMessage(result)
                    .setPositiveButton("OK", null)
                    .show();
        }));
        addGap(cpuPanel, 8);
        cpuPanel.addView(actionButton("RUN STAGE 4B KERNEL HLE TEST", true, () -> {
            String result = NativeBridge.runStage4BKernelHleSelfTest();
            new AlertDialog.Builder(this)
                    .setTitle("Stage 4B Xbox kernel HLE self-test")
                    .setMessage(result)
                    .setPositiveButton("OK", null)
                    .show();
        }));
        addGap(cpuPanel, 8);
        cpuPanel.addView(actionButton("RUN STAGE 4B XBE EXECUTION SESSION TEST", true, () -> {
            String result = NativeBridge.runStage4BXbeSessionSelfTest();
            new AlertDialog.Builder(this)
                    .setTitle("Stage 4B XBE execution session self-test")
                    .setMessage(result)
                    .setPositiveButton("OK", null)
                    .show();
        }));
        addGap(cpuPanel, 8);
        cpuPanel.addView(actionButton("RUN STAGE 4D GUEST MEMORY / SCHEDULER TEST", true, () -> {
            String result = NativeBridge.runStage4DGuestMemorySchedulerSelfTest();
            new AlertDialog.Builder(this)
                    .setTitle("Stage 4D guest memory and scheduler self-test")
                    .setMessage(result)
                    .setPositiveButton("OK", null)
                    .show();
        }));
        addGap(cpuPanel, 8);
        cpuPanel.addView(actionButton("RUN STAGE 4E EVENT / SCHEDULER / PAGING TEST", true, () -> {
            String result = NativeBridge.runStage4ESystemSelfTest();
            new AlertDialog.Builder(this)
                    .setTitle("Stage 4E Android-native event, scheduler and paging smoke test")
                    .setMessage(result)
                    .setPositiveButton("OK", null)
                    .show();
        }));
        addGap(cpuPanel, 8);
        cpuPanel.addView(actionButton("RUN X87 PRECISION / EXCEPTION TEST", false, () -> {
            String result = NativeBridge.runCpuX87PrecisionSelfTest();
            new AlertDialog.Builder(this)
                    .setTitle("x87 precision and exception self-test")
                    .setMessage(result)
                    .setPositiveButton("OK", null)
                    .show();
        }));
        screenContent.addView(cpuPanel, matchWrap());
    }

    private void showAbout() {
        screenContent.removeAllViews();
        addText(screenContent, "ABOUT OGX MOBILE", 25, TEXT, true);
        addText(screenContent, "Original Xbox emulator project for Android ARM64.",
                12, MUTED, false);
        addGap(screenContent, 14);
        LinearLayout card = panel();
        card.setOrientation(LinearLayout.VERTICAL);
        card.setPadding(dp(16), dp(16), dp(16), dp(16));
        card.addView(text("STAGE 4E — KERNEL DISPATCHER + THREAD API + VIRTUAL MEMORY MODEL", 13, CYAN, true));
        addGap(card, 8);
        card.addView(text(NativeBridge.getBuildInfo(), 11, TEXT, false));
        addGap(card, 12);
        card.addView(text("IMPLEMENTED IN THIS BUILD", 10, MUTED, true));
        addBullet(card, "Landscape dashboard and tab navigation");
        addBullet(card, "Game file import through Android Storage Access Framework");
        addBullet(card, "Local game library metadata and remove/rescan actions");
        addBullet(card, "Vulkan instance, Android surface, swapchain and graphics pipeline");
        addBullet(card, "OpenGL ES 3.x EGL context and GLSL diagnostic triangle");
        addBullet(card, "Native render thread, frame pacing and renderer status reporting");
        addBullet(card, "C++20 JNI bridge and ARM64 build configuration");
        addBullet(card, "Initial x86-32 interpreter subset: MOV, integer ALU, flags, ModRM/SIB, stack, branches and HLT");
        addBullet(card, "Group-2 ROL/ROR/RCL/RCR and SHL/SHR/SAR, including immediate, one and CL counts");
        addBullet(card, "Group-3 MUL/IMUL/DIV/IDIV with checked divide faults");
        addBullet(card, "MOVS/STOS/LODS/CMPS/SCAS byte, word and dword forms");
        addBullet(card, "BT/BTS/BTR/BTC, BSF/BSR, BSWAP, SETcc/CMOVcc, SHLD/SHRD and extended IMUL");
        addBullet(card, "REP/REPE/REPNE, DF-aware index updates, ES destination and source segment overrides");
        addBullet(card, "Bounded guest-memory reads/writes with explicit memory-fault results");
        addBullet(card, "Deterministic Binary80 x87 add/subtract/multiply/divide core and supported register/memory forms");
        addBullet(card, "Stage 3K ARM64 JIT subset: register and immediate ALU, CMP/TEST, absolute GuestMemory MOV, short/near Jcc and JMP");
        addBullet(card, "Stage 3L MMX: MOVQ, PAND/POR/PXOR, PADDB/PADDW/PADDD, PSUBB/PSUBW/PSUBD, PCMPEQB/PCMPEQW/PCMPEQD and EMMS");
        addBullet(card, "Stage 3L SSE1 moves and logic: MOVUPS, aligned MOVAPS, scalar MOVSS, ANDPS/ORPS/XORPS");
        addBullet(card, "Stage 3M SSE1: deterministic ADDPS/ADDSS, SUBPS/SUBSS, MULPS/MULSS and DIVPS/DIVSS");
        addBullet(card, "Stage 3M MXCSR: LDMXCSR/STMXCSR, four rounding modes, sticky flags, exception masks and FTZ");
        addBullet(card, "Eight 128-bit XMM registers and 32-bit MXCSR state");
        addBullet(card, "Stage 3N legacy 32-bit FXSAVE/FXRSTOR 512-byte image: x87/MMX, XMM0-7, MXCSR, pointer fields and physical abridged FTW");
        addBullet(card, "Stage 3N x87/MMX/SSE CR0.EM/MP/TS gates, independent CR4.OSFXSR/OSXMMEXCPT bits and deferred #NM/#XM event latching");
        addBullet(card, "Stage 4B kernel thunk import resolution with function/data ordinal classification and bounded HLE traps");
        addBullet(card, "Stage 4B deterministic HLE services: IRQL, performance/system time, stall, and selected kernel data exports");
        addBullet(card, "Stage 4B XBE execution-session bootstrap: decoded executable entry point, bounded guest stack and instruction-budgeted interpreter slices");
        addBullet(card, "Stage 4C read-only XDVDFS ISO/XISO mounting with standard, rebuilt and selected partition-offset layouts");
        addBullet(card, "Stage 4C lazy directory/file reads, case-insensitive default.xbe discovery and 32 MiB bounded XBE extraction");
        addBullet(card, "Stage 4C random-access file-descriptor reads; large ISO files are not copied into Android heap");
        addBullet(card, "Stage 4C non-seekable SAF provider fallback: bounded 1 MiB streaming copy to private cache (16 GiB hard cap)");
        addBullet(card, "Stage 4D 4 KiB guest page permissions derived from XBE section flags; instruction fetch requires execute access");
        addBullet(card, "Stage 4D bounded first-fit guest allocator for kernel pool/contiguous memory, RW/NX allocations, zero-on-allocate/free and free-page revocation");
        addBullet(card, "Stage 4D XBE execution session obtains a bounded guest stack from the kernel allocator and preserves the last CPU state at HLT");
        addBullet(card, "Stage 4D cooperative saved-CPU-context scheduler foundation with round-robin yield and runnable/blocked/terminated states");
        addBullet(card, "Stage 4E notification/synchronization events, semaphore and mutant dispatcher objects with bounded FIFO wait queues");
        addBullet(card, "Stage 4E KeWaitForSingleObject block/wake, event/semaphore signal, recursive mutant ownership and abandoned-mutant wake result");
        addBullet(card, "Stage 4E staged PsCreateSystemThread/PsTerminateSystemThread profile with per-thread guest stack, saved CPU context, output handle/ID and return trampoline");
        addBullet(card, "Stage 4E explicit 32-bit non-PAE 4 KiB page-directory/page-table walker, CR3 validation and bounded guest virtual-address allocator");
        addBullet(card, "Stage 4E limited LGDT/LIDT and same-CPL flat 32-bit IDT interrupt/trap-gate delivery for pending no-error-code exceptions");
        addBullet(card, "Bounded JIT cache, W^X executable mapping and conservative guest-memory write invalidation");
        addGap(card, 12);
        card.addView(text("NOT IMPLEMENTED YET", 10, MUTED, true));
        addBullet(card, "Full Pentium III coverage, SSE2, additional SSE1 operations, DAZ support, many x87 instructions and complete precision/exception corner cases");
        addBullet(card, "Full x86 hardware paging integration into every CPU memory access, page-fault/error-code delivery, TLB, PAE and complete segmentation/privilege transitions");
        addBullet(card, "IDT/GDT task gates, TSS stack switching, error-code exceptions, external interrupt prioritization and complete CR0/CR3/CR4 semantics");
        addBullet(card, "Broader ARM64 JIT coverage including SIMD lowering, SIB/base-index addressing, block linking, precise code-page invalidation, paging and full exception/interrupt delivery");
        addBullet(card, "Complete Xbox kernel compatibility, retail XBE startup/TLS/APCs/timed waits, priority/preemptive scheduler, exact KTHREAD/KOBJECT layouts and all PsCreateSystemThread ABI variants");
        addBullet(card, "NV2A/Direct3D translation, MCPX audio and actual in-game rendering");
        addGap(card, 10);
        card.addView(text("Imported ISO/XISO images can be mounted read-only and browsed through XDVDFS. Stage 4D enforces section-derived 4 KiB guest permissions and provides bounded RW/NX kernel allocations. Stage 4E adds a deterministic single-vCPU dispatcher/thread model, an explicit non-PAE page-table walker and limited same-CPL IDT delivery. The page-table walker is not yet routed through every CPU load/store; CR0.PG activation remains gated. PsCreateSystemThread is a staged 5-argument runtime profile (with configurable 20/24-byte stdcall cleanup), not a universal retail ABI implementation. Guest KOBJECT mirrors are partial and thread/dispatcher state remains in bounded host metadata. TRY XBE BOOTSTRAP is still a bounded diagnostic, not retail gameplay. NV2A graphics, MCPX audio, full Xbox startup, and on-device performance validation are not connected. Playable status is never inferred from parser or micro-test success.",
                11, TEXT, false));
        screenContent.addView(card, matchWrap());
    }

    private void addBullet(LinearLayout parent, String value) {
        TextView bullet = text("•  " + value, 11, TEXT, false);
        bullet.setPadding(0, dp(4), 0, dp(4));
        parent.addView(bullet, matchWrap());
    }

    private LinearLayout metricCard(String label, String value, String description) {
        LinearLayout card = panel();
        card.setOrientation(LinearLayout.VERTICAL);
        card.setPadding(dp(12), dp(9), dp(12), dp(7));
        card.addView(text(label, 9, MUTED, true));
        card.addView(text(value, 18, TEXT, true));
        card.addView(text(description, 9, CYAN, false));
        return card;
    }

    private View gameTile(String title, String sub, String action, Runnable click, int seed) {
        LinearLayout tile = new LinearLayout(this);
        tile.setOrientation(LinearLayout.VERTICAL);
        tile.setPadding(dp(13), dp(12), dp(13), dp(12));
        int[][] palettes = {
                {0xFF164C8D, 0xFF101B43}, {0xFF1B667A, 0xFF122B50},
                {0xFF443C85, 0xFF15264D}, {0xFF255C76, 0xFF142344}
        };
        int[] colors = palettes[Math.abs(seed) % palettes.length];
        GradientDrawable bg = new GradientDrawable(GradientDrawable.Orientation.TL_BR, colors);
        bg.setCornerRadius(dp(13));
        bg.setStroke(dp(1), 0x555C9DEB);
        tile.setBackground(bg);
        TextView tileMark = text("OGX  /  XBOX", 9, 0xFFB7D9FF, true);
        tileMark.setLetterSpacing(0.11f);
        tile.addView(tileMark);
        View spacer = new View(this);
        tile.addView(spacer, new LinearLayout.LayoutParams(1, dp(21)));
        TextView titleView = text(title, 14, Color.WHITE, true);
        titleView.setMaxLines(2);
        titleView.setEllipsize(android.text.TextUtils.TruncateAt.END);
        tile.addView(titleView);
        TextView subView = text(sub, 10, 0xFFCDDEF5, false);
        subView.setMaxLines(1);
        subView.setEllipsize(android.text.TextUtils.TruncateAt.END);
        tile.addView(subView);
        View gap = new View(this);
        tile.addView(gap, new LinearLayout.LayoutParams(1, dp(12)));
        TextView btn = actionButton(action, false, click);
        btn.setTextSize(9);
        tile.addView(btn);
        LinearLayout.LayoutParams lp = new LinearLayout.LayoutParams(dp(205), dp(155));
        lp.setMargins(0, 0, dp(9), 0);
        tile.setLayoutParams(lp);
        return tile;
    }

    private Spinner settingSpinner(String[] options, String key, String defaultValue) {
        Spinner spinner = new Spinner(this);
        ArrayAdapter<String> adapter = new ArrayAdapter<>(this,
                android.R.layout.simple_spinner_item, Arrays.asList(options));
        adapter.setDropDownViewResource(android.R.layout.simple_spinner_dropdown_item);
        spinner.setAdapter(adapter);
        String saved = getPreferences(MODE_PRIVATE).getString(key, defaultValue);
        int selected = Arrays.asList(options).indexOf(saved);
        spinner.setSelection(Math.max(0, selected));
        spinner.setPadding(dp(8), dp(3), dp(8), dp(3));
        return spinner;
    }

    private void addSetting(LinearLayout parent, String label, Spinner spinner, String description) {
        LinearLayout row = new LinearLayout(this);
        row.setOrientation(LinearLayout.VERTICAL);
        TextView labelView = text(label, 11, TEXT, true);
        row.addView(labelView);
        LinearLayout controlRow = new LinearLayout(this);
        controlRow.setGravity(Gravity.CENTER_VERTICAL);
        GradientDrawable spinnerBg = roundRect(0xFF101F3A, dp(8), 0x55527DBB);
        spinner.setBackground(spinnerBg);
        controlRow.addView(spinner, new LinearLayout.LayoutParams(0, dp(44), 1f));
        row.addView(controlRow);
        TextView desc = text(description, 9, MUTED, false);
        row.addView(desc);
        LinearLayout.LayoutParams lp = matchWrap();
        lp.bottomMargin = dp(10);
        parent.addView(row, lp);
    }

    private void refreshHardwareInfo() {
        if (hardwareInfoText != null) hardwareInfoText.setText("Checking device…");
        worker.execute(() -> {
            String report = collectHardwareReport();
            String vk = NativeBridge.getVulkanDeviceInfo();
            postUiIfAlive(() -> {
                hardwareReport = report;
                vulkanReport = vk;
                if (hardwareInfoText != null) hardwareInfoText.setText(hardwareReport);
                if (activeTab.equals("SETTINGS")) showSettings();
            });
        });
    }

    private String collectHardwareReport() {
        StringBuilder out = new StringBuilder();
        out.append("Device: ").append(Build.MANUFACTURER).append(' ').append(Build.MODEL).append('\n');
        out.append("Android: ").append(Build.VERSION.RELEASE)
                .append(" (API ").append(Build.VERSION.SDK_INT).append(")\n");
        out.append("ABI: ").append(Arrays.toString(Build.SUPPORTED_ABIS)).append('\n');

        ActivityManager manager = (ActivityManager) getSystemService(ACTIVITY_SERVICE);
        if (manager != null) {
            ActivityManager.MemoryInfo memory = new ActivityManager.MemoryInfo();
            manager.getMemoryInfo(memory);
            out.append("Total RAM: ").append(formatBytes(memory.totalMem)).append('\n');
            out.append("Available RAM: ").append(formatBytes(memory.availMem)).append('\n');
            out.append("Low-memory device: ").append(memory.lowMemory ? "Yes" : "No").append('\n');
            ConfigurationInfo config = manager.getDeviceConfigurationInfo();
            int gl = config != null ? config.reqGlEsVersion : 0;
            out.append("Advertised OpenGL ES: ")
                    .append((gl >>> 16) & 0xFFFF).append('.')
                    .append(gl & 0xFFFF).append('\n');
        }

        PackageManager pm = getPackageManager();
        boolean vkLevel = pm.hasSystemFeature(PackageManager.FEATURE_VULKAN_HARDWARE_LEVEL);
        boolean vkVersion = pm.hasSystemFeature(PackageManager.FEATURE_VULKAN_HARDWARE_VERSION);
        out.append("Vulkan feature level advertised: ").append(vkLevel ? "Yes" : "No").append('\n');
        out.append("Vulkan version feature advertised: ").append(vkVersion ? "Yes" : "No").append('\n');
        out.append("Native library: ").append(NativeBridge.isLoaded() ? "Loaded" : "Not loaded");
        return out.toString();
    }

    private void launchRenderTest(String backend, String fps, String resolution) {
        Intent intent = new Intent(this, RenderTestActivity.class);
        intent.putExtra("backend", backend);
        intent.putExtra("fps", fps);
        intent.putExtra("resolution", resolution);
        startActivity(intent);
    }

    private void launchGamePicker() {
        Intent intent = new Intent(Intent.ACTION_OPEN_DOCUMENT);
        intent.addCategory(Intent.CATEGORY_OPENABLE);
        intent.setType("*/*");
        intent.addFlags(Intent.FLAG_GRANT_READ_URI_PERMISSION | Intent.FLAG_GRANT_PERSISTABLE_URI_PERMISSION);
        try {
            startActivityForResult(intent, REQUEST_IMPORT_GAME);
        } catch (Exception error) {
            toast("File picker could not be opened: " + error.getMessage());
        }
    }

    @Override
    protected void onActivityResult(int requestCode, int resultCode, Intent data) {
        super.onActivityResult(requestCode, resultCode, data);
        if (requestCode != REQUEST_IMPORT_GAME || resultCode != RESULT_OK || data == null || data.getData() == null) {
            return;
        }
        Uri uri = data.getData();
        try {
            int flags = data.getFlags() & (Intent.FLAG_GRANT_READ_URI_PERMISSION | Intent.FLAG_GRANT_WRITE_URI_PERMISSION);
            getContentResolver().takePersistableUriPermission(uri, flags & Intent.FLAG_GRANT_READ_URI_PERMISSION);
        } catch (SecurityException ignored) {
            // Some document providers grant only temporary access. The URI is still added for this session.
        }

        FileMetadata metadata = readMetadata(uri);
        for (GameEntry item : games) {
            if (item.uri.equals(uri.toString())) {
                toast("This file is already in your library.");
                showTab("LIBRARY");
                return;
            }
        }
        GameEntry entry = new GameEntry(metadata.name, uri.toString(), metadata.size, System.currentTimeMillis());
        games.add(entry);
        saveGames();
        toast("Added to library. Open Details to mount/inspect ISO/XISO or validate XBE.");
        showTab("LIBRARY");
    }

    private FileMetadata readMetadata(Uri uri) {
        String name = "Imported Xbox file";
        long size = -1;
        Cursor cursor = null;
        try {
            cursor = getContentResolver().query(uri,
                    new String[]{OpenableColumns.DISPLAY_NAME, OpenableColumns.SIZE},
                    null, null, null);
            if (cursor != null && cursor.moveToFirst()) {
                int nameIndex = cursor.getColumnIndex(OpenableColumns.DISPLAY_NAME);
                int sizeIndex = cursor.getColumnIndex(OpenableColumns.SIZE);
                if (nameIndex >= 0 && !cursor.isNull(nameIndex)) name = cursor.getString(nameIndex);
                if (sizeIndex >= 0 && !cursor.isNull(sizeIndex)) size = cursor.getLong(sizeIndex);
            }
        } catch (Exception ignored) {
            // Keep fallback metadata when a provider cannot expose file details.
        } finally {
            if (cursor != null) cursor.close();
        }
        return new FileMetadata(name, size);
    }

    private void showGameDetails(GameEntry entry) {
        String extension = entry.formatLabel();
        String message = "File: " + entry.name
                + "\nFormat: " + extension
                + "\nSize: " + formatBytes(entry.size)
                + "\nAdded: " + entry.addedAt
                + "\n\nCompatibility: NOT TESTED"
                + (extension.equals("XBE EXECUTABLE")
                    ? "\n\nStage 4A/4B can parse/map a standalone XBE and inspect kernel imports. This action validates metadata only; retail game startup and hardware emulation are incomplete."
                    : "\n\nStage 4C mounts supported Original Xbox ISO/XISO images read-only and browses XDVDFS. Stage 4D adds section-derived guest page permissions and bounded kernel memory pools. Stage 4E adds dispatcher wait/wake, staged guest-thread HLE and an explicit non-PAE page-table model. The page-table walker is not yet wired through all CPU memory accesses, and XBE bootstrap remains diagnostic; retail gameplay is not implemented.");
        AlertDialog.Builder builder = new AlertDialog.Builder(this)
                .setTitle(entry.name)
                .setMessage(message)
                .setPositiveButton("CLOSE", null)
                .setNeutralButton("REMOVE", (dialog, which) -> removeGame(entry));
        String lowerName = entry.name.toLowerCase(Locale.ROOT);
        if (lowerName.endsWith(".xbe")) {
            builder.setNegativeButton("INSPECT XBE + IMPORTS", (dialog, which) -> validateXbeFile(entry));
        } else if (lowerName.endsWith(".iso") || lowerName.endsWith(".xiso")) {
            builder.setNegativeButton("MOUNT / SCAN XISO", (dialog, which) -> inspectDiscImage(entry));
        }
        builder.show();
    }

    private void inspectDiscImage(GameEntry entry) {
        toast("Mounting ISO/XISO read-only and scanning XDVDFS in the background…");
        worker.execute(() -> {
            final String report = runDiscImageOperation(entry, false);
            postUiIfAlive(() -> {
                AlertDialog.Builder builder = new AlertDialog.Builder(this)
                        .setTitle("Stage 4C — XDVDFS disc scan")
                        .setMessage(report)
                        .setNegativeButton("CLOSE", null);
                if (report.contains("DEFAULT_XBE=YES")) {
                    builder.setPositiveButton("TRY XBE BOOTSTRAP", (dialog, which) ->
                            tryDiscXbeBootstrap(entry));
                }
                builder.show();
            });
        });
    }

    private void tryDiscXbeBootstrap(GameEntry entry) {
        toast("Starting a bounded XBE interpreter diagnostic; this is not gameplay…");
        worker.execute(() -> {
            final String report = runDiscImageOperation(entry, true);
            postUiIfAlive(() -> new AlertDialog.Builder(this)
                    .setTitle("Stage 4C — XBE bootstrap diagnostic")
                    .setMessage(report)
                    .setPositiveButton("OK", null)
                    .show());
        });
    }

    /** Opens a seekable SAF descriptor directly, with a streaming-to-cache fallback for pipe providers. */
    private String runDiscImageOperation(GameEntry entry, boolean bootstrap) {
        String directFailure = "Document provider did not return a seekable file descriptor.";
        try (ParcelFileDescriptor descriptor = getContentResolver()
                .openFileDescriptor(Uri.parse(entry.uri), "r")) {
            if (descriptor != null) {
                String report = bootstrap
                        ? NativeBridge.tryDiscXbeBootstrap(descriptor.getFd())
                        : NativeBridge.inspectDiscImage(descriptor.getFd());
                if (!report.contains("SEEKABLE_SOURCE_REQUIRED")) return report;
                directFailure = report;
            }
        } catch (Exception error) {
            directFailure = error.getMessage() == null ? error.getClass().getSimpleName() : error.getMessage();
        }

        try {
            File cachedImage = copyDiscImageToSeekableCache(entry);
            try (ParcelFileDescriptor descriptor = ParcelFileDescriptor.open(
                    cachedImage, ParcelFileDescriptor.MODE_READ_ONLY)) {
                String report = bootstrap
                        ? NativeBridge.tryDiscXbeBootstrap(descriptor.getFd())
                        : NativeBridge.inspectDiscImage(descriptor.getFd());
                return report + "\n\nSource note: the document provider supplied a non-seekable stream; OGX made a bounded streaming copy in its private app cache to support random-access XDVDFS reads.";
            }
        } catch (Exception error) {
            return "FAIL | Direct ISO/XISO access was unavailable: " + directFailure
                    + "\nCache fallback failed: " + (error.getMessage() == null
                    ? error.getClass().getSimpleName() : error.getMessage());
        }
    }

    /** Copies with a fixed buffer to disk; the full ISO/XISO is never held in the Java heap. */
    private File copyDiscImageToSeekableCache(GameEntry entry) throws IOException {
        if (entry.size > MAX_SEEKABLE_CACHE_BYTES) {
            throw new IOException("Image exceeds the 16 GiB seekable-cache safety limit.");
        }
        File directory = null;
        File[] cacheRoots = new File[]{getExternalCacheDir(), getCacheDir()};
        for (File cacheRoot : cacheRoots) {
            if (cacheRoot == null) continue;
            File candidate = new File(cacheRoot, "ogx-disc-cache");
            if ((candidate.isDirectory() || candidate.mkdirs()) && candidate.canWrite()) {
                directory = candidate;
                break;
            }
        }
        if (directory == null) throw new IOException("Could not create a writable private disc-image cache directory.");
        String key = Integer.toHexString(entry.uri.hashCode()) + "-" + Long.toHexString(entry.added);
        File cached = new File(directory, key + ".xboximg");
        if (cached.isFile() && cached.length() > 0L
                && (entry.size <= 0L || cached.length() == entry.size)) return cached;
        if (entry.size > 0L && directory.getUsableSpace() < entry.size + CACHE_FREE_SPACE_RESERVE) {
            throw new IOException("Not enough free app-cache storage for a seekable copy of this ISO/XISO.");
        }

        // Keep one large image cache entry at a time to avoid consuming storage on a 4 GB-class device.
        File[] previous = directory.listFiles();
        if (previous != null) {
            for (File file : previous) {
                if (!file.equals(cached) && file.isFile()) file.delete();
            }
        }
        File partial = new File(directory, key + ".partial");
        if (partial.exists() && !partial.delete()) throw new IOException("Could not clear the incomplete cache file.");

        long copied = 0L;
        try (InputStream input = getContentResolver().openInputStream(Uri.parse(entry.uri));
             FileOutputStream output = new FileOutputStream(partial, false)) {
            if (input == null) throw new IOException("Document provider did not open an input stream.");
            byte[] buffer = new byte[1024 * 1024];
            int count;
            while ((count = input.read(buffer)) != -1) {
                throwIfActivityCancelled();
                copied += count;
                if (copied > MAX_SEEKABLE_CACHE_BYTES || (entry.size > 0L && copied > entry.size)) {
                    throw new IOException("Streamed image exceeded the declared size or 16 GiB cache limit.");
                }
                if (directory.getUsableSpace() < count + CACHE_FREE_SPACE_RESERVE) {
                    throw new IOException("App-cache storage became full while copying the disc image.");
                }
                output.write(buffer, 0, count);
            }
            output.flush();
            output.getFD().sync();
        } catch (Exception error) {
            partial.delete();
            if (error instanceof IOException) throw (IOException) error;
            throw new IOException("Could not stream the ISO/XISO into app cache.", error);
        }
        if (copied == 0L || (entry.size > 0L && copied != entry.size)) {
            partial.delete();
            throw new IOException("Streamed image size does not match the imported document metadata.");
        }
        if (cached.exists() && !cached.delete()) {
            partial.delete();
            throw new IOException("Could not replace the previous cached image.");
        }
        if (!partial.renameTo(cached)) {
            partial.delete();
            throw new IOException("Could not finalize the seekable disc-image cache.");
        }
        return cached;
    }

    private void validateXbeFile(GameEntry entry) {
        final long maximumFileBytes = 32L * 1024L * 1024L;
        if (entry.size > maximumFileBytes) {
            toast("XBE validation is limited to 32 MiB per file to control transient RAM use.");
            return;
        }
        toast("Reading XBE and checking kernel imports in the background…");
        worker.execute(() -> {
            String report;
            try (InputStream input = getContentResolver().openInputStream(Uri.parse(entry.uri))) {
                if (input == null) throw new IllegalStateException("Document provider did not open the file.");
                ByteArrayOutputStream output = new ByteArrayOutputStream(
                        entry.size > 0 ? (int) Math.min(entry.size, 1024L * 1024L) : 32 * 1024);
                byte[] buffer = new byte[32 * 1024];
                int count;
                long total = 0L;
                while ((count = input.read(buffer)) != -1) {
                    throwIfActivityCancelled();
                    total += count;
                    if (total > maximumFileBytes) {
                        throw new IllegalArgumentException("XBE file exceeds the 32 MiB safety limit.");
                    }
                    output.write(buffer, 0, count);
                }
                report = NativeBridge.inspectXbe(output.toByteArray());
            } catch (Exception error) {
                report = "FAIL | Could not read/validate XBE: " + error.getMessage();
            }
            final String finalReport = report;
            postUiIfAlive(() -> new AlertDialog.Builder(this)
                    .setTitle("Stage 4A/4B — XBE + kernel import inspection")
                    .setMessage(finalReport)
                    .setPositiveButton("OK", null)
                    .show());
        });
    }

    private void removeGame(GameEntry entry) {
        games.remove(entry);
        saveGames();
        try {
            Uri uri = Uri.parse(entry.uri);
            getContentResolver().releasePersistableUriPermission(uri, Intent.FLAG_GRANT_READ_URI_PERMISSION);
        } catch (Exception ignored) {
            // Provider may not support persistable permission release.
        }
        toast("Removed from library.");
        showTab("LIBRARY");
    }

    private void rescanLibrary() {
        int accessible = 0;
        int missing = 0;
        for (GameEntry game : games) {
            try (android.os.ParcelFileDescriptor ignored = getContentResolver()
                    .openFileDescriptor(Uri.parse(game.uri), "r")) {
                accessible++;
            } catch (Exception error) {
                missing++;
            }
        }
        new AlertDialog.Builder(this)
                .setTitle("Library scan complete")
                .setMessage("Readable file references: " + accessible + "\nUnavailable references: " + missing
                        + "\n\nThis scan checks storage access only. It does not validate Xbox game compatibility.")
                .setPositiveButton("OK", null)
                .show();
    }

    private void loadGames() {
        String raw = getPreferences(MODE_PRIVATE).getString(PREF_GAMES, "[]");
        try {
            JSONArray array = new JSONArray(raw);
            for (int i = 0; i < array.length(); i++) {
                JSONObject object = array.getJSONObject(i);
                games.add(new GameEntry(
                        object.optString("name", "Imported Xbox file"),
                        object.optString("uri", ""),
                        object.optLong("size", -1),
                        object.optLong("added", System.currentTimeMillis())));
            }
        } catch (JSONException ignored) {
            games.clear();
        }
    }

    private void saveGames() {
        JSONArray array = new JSONArray();
        for (GameEntry game : games) {
            JSONObject object = new JSONObject();
            try {
                object.put("name", game.name);
                object.put("uri", game.uri);
                object.put("size", game.size);
                object.put("added", game.added);
                array.put(object);
            } catch (JSONException ignored) {
                // A single malformed row must not stop saving the rest of the library.
            }
        }
        getPreferences(MODE_PRIVATE).edit().putString(PREF_GAMES, array.toString()).apply();
    }

    private LinearLayout panel() {
        LinearLayout panel = new LinearLayout(this);
        panel.setBackground(roundRect(PANEL, dp(13), 0x334C78B8));
        return panel;
    }

    private TextView actionButton(String label, boolean primary, Runnable action) {
        TextView button = new TextView(this);
        button.setText(label);
        button.setTextColor(Color.WHITE);
        button.setTextSize(10);
        button.setGravity(Gravity.CENTER);
        button.setTypeface(Typeface.create("sans-serif-medium", Typeface.BOLD));
        button.setLetterSpacing(0.06f);
        button.setPadding(dp(13), dp(10), dp(13), dp(10));
        GradientDrawable bg = primary
                ? new GradientDrawable(GradientDrawable.Orientation.LEFT_RIGHT,
                    new int[]{Color.rgb(43, 135, 246), Color.rgb(40, 91, 202)})
                : roundRect(0xFF172B4B, dp(9), 0x885A91D3);
        bg.setCornerRadius(dp(9));
        button.setBackground(bg);
        button.setClickable(true);
        button.setFocusable(true);
        button.setOnClickListener(v -> action.run());
        return button;
    }

    private TextView pill(String label, int background, int foreground) {
        TextView view = text(label, 9, foreground, true);
        view.setGravity(Gravity.CENTER);
        view.setPadding(dp(11), 0, dp(11), 0);
        view.setBackground(roundRect(background, dp(20), 0x55519EE8));
        return view;
    }

    private TextView text(String value, int size, int color, boolean bold) {
        TextView view = new TextView(this);
        view.setText(value);
        view.setTextSize(size);
        view.setTextColor(color);
        view.setTypeface(Typeface.create(bold ? "sans-serif-medium" : "sans-serif",
                bold ? Typeface.BOLD : Typeface.NORMAL));
        view.setGravity(Gravity.CENTER_VERTICAL);
        return view;
    }

    private void addText(LinearLayout parent, String value, int size, int color, boolean bold) {
        parent.addView(text(value, size, color, bold), matchWrap());
    }

    private void addGap(LinearLayout parent, int heightDp) {
        parent.addView(new View(this), new LinearLayout.LayoutParams(1, dp(heightDp)));
    }

    private View horizontalGap(int widthDp) {
        return new View(this);
    }

    private GradientDrawable roundRect(int color, int radiusDp, int strokeColor) {
        GradientDrawable bg = new GradientDrawable();
        bg.setColor(color);
        bg.setCornerRadius(dp(radiusDp));
        if (strokeColor != 0) bg.setStroke(dp(1), strokeColor);
        return bg;
    }

    private LinearLayout.LayoutParams matchWrap() {
        return new LinearLayout.LayoutParams(LinearLayout.LayoutParams.MATCH_PARENT,
                LinearLayout.LayoutParams.WRAP_CONTENT);
    }

    private int dp(int value) {
        return Math.round(value * getResources().getDisplayMetrics().density);
    }

    private String formatBytes(long bytes) {
        if (bytes < 0) return "Size unknown";
        if (bytes < 1024) return bytes + " B";
        double value = bytes;
        String[] units = {"B", "KB", "MB", "GB", "TB"};
        int unit = 0;
        while (value >= 1024 && unit < units.length - 1) {
            value /= 1024;
            unit++;
        }
        return String.format(Locale.US, "%.1f %s", value, units[unit]);
    }

    private void toast(String message) {
        if (activityDestroyed || isFinishing() || isDestroyed()) return;
        Toast.makeText(this, message, Toast.LENGTH_LONG).show();
    }

    private void postUiIfAlive(Runnable action) {
        if (activityDestroyed || isFinishing() || isDestroyed()) return;
        runOnUiThread(() -> {
            if (!activityDestroyed && !isFinishing() && !isDestroyed()) action.run();
        });
    }

    private void throwIfActivityCancelled() throws InterruptedIOException {
        if (activityDestroyed || Thread.currentThread().isInterrupted()) {
            throw new InterruptedIOException("Background operation cancelled because the activity is stopping.");
        }
    }

    @Override
    protected void onStart() {
        super.onStart();
        if (backgroundView != null) backgroundView.setAnimating(true);
    }

    @Override
    protected void onStop() {
        if (backgroundView != null) backgroundView.setAnimating(false);
        super.onStop();
    }

    @Override
    protected void onDestroy() {
        activityDestroyed = true;
        worker.shutdownNow();
        getWindow().clearFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON);
        super.onDestroy();
    }

    private static final class FileMetadata {
        final String name;
        final long size;
        FileMetadata(String name, long size) {
            this.name = name;
            this.size = size;
        }
    }

    private static final class GameEntry {
        final String name;
        final String uri;
        final long size;
        final long added;
        final String addedAt;

        GameEntry(String name, String uri, long size, long added) {
            this.name = name == null || name.trim().isEmpty() ? "Imported Xbox file" : name;
            this.uri = uri == null ? "" : uri;
            this.size = size;
            this.added = added;
            this.addedAt = android.text.format.DateFormat.format("yyyy-MM-dd HH:mm", added).toString();
        }

        String formatLabel() {
            String lower = name.toLowerCase(Locale.ROOT);
            if (lower.endsWith(".xiso")) return "XISO IMAGE";
            if (lower.endsWith(".iso")) return "ISO IMAGE";
            if (lower.endsWith(".xbe")) return "XBE EXECUTABLE";
            return "UNKNOWN FILE TYPE";
        }
    }

    /** Lightweight animated gradient background for the console-inspired dashboard. */
    private static final class AuroraBackgroundView extends View {
        private final Paint paint = new Paint(Paint.ANTI_ALIAS_FLAG);
        private boolean animating = true;

        AuroraBackgroundView(Activity context) {
            super(context);
            setWillNotDraw(false);
        }

        void setAnimating(boolean enabled) {
            animating = enabled;
            if (enabled) postInvalidateOnAnimation();
        }

        @Override
        protected void onDraw(Canvas canvas) {
            super.onDraw(canvas);
            float width = getWidth();
            float height = getHeight();
            paint.setShader(new LinearGradient(0, 0, width, height,
                    new int[]{Color.rgb(7, 13, 29), Color.rgb(12, 28, 57), Color.rgb(5, 10, 25)},
                    null, Shader.TileMode.CLAMP));
            canvas.drawRect(0, 0, width, height, paint);
            paint.setShader(null);

            float phase = (SystemClock.uptimeMillis() % 12000L) / 12000f;
            float x1 = width * (0.72f + 0.08f * (float) Math.sin(phase * Math.PI * 2));
            float y1 = height * 0.28f;
            paint.setShader(new RadialGradient(x1, y1, Math.max(width, height) * 0.70f,
                    new int[]{0x443A8DFF, 0x113A8DFF, 0x003A8DFF},
                    new float[]{0f, 0.42f, 1f}, Shader.TileMode.CLAMP));
            canvas.drawRect(0, 0, width, height, paint);
            paint.setShader(null);

            paint.setColor(0x123E9CEB);
            paint.setStrokeWidth(1f);
            float baseline = height * 0.78f;
            for (int i = 0; i < 8; i++) {
                float y = baseline + i * dpStatic(getContext(), 18);
                canvas.drawLine(width * 0.50f, y, width, y, paint);
            }
            paint.setColor(0x0D8CCBFF);
            canvas.drawLine(width * 0.58f, 0, width * 0.93f, height, paint);

            if (animating) postInvalidateDelayed(70);
        }

        private static float dpStatic(android.content.Context context, int value) {
            return value * context.getResources().getDisplayMetrics().density;
        }
    }
}
