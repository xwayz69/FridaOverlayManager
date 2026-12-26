package com.maximgimang.injektor;

import android.app.Notification;
import android.app.NotificationChannel;
import android.app.NotificationManager;
import android.app.Service;
import android.content.Intent;
import android.graphics.Color;
import android.graphics.PixelFormat;
import android.graphics.Typeface;
import android.graphics.drawable.GradientDrawable;
import android.os.Build;
import android.os.Handler;
import android.os.IBinder;
import android.os.Looper;
import android.view.Gravity;
import android.view.MotionEvent;
import android.view.View;
import android.view.WindowManager;
import android.widget.Button;
import android.widget.CompoundButton;
import android.widget.FrameLayout;
import android.widget.LinearLayout;
import android.widget.ScrollView;
import android.widget.SeekBar;
import android.widget.Switch;
import android.widget.TextView;

import java.util.Locale;

import org.json.JSONArray;
import org.json.JSONObject;

import java.io.BufferedReader;
import java.io.File;
import java.io.FileInputStream;
import java.io.FileOutputStream;
import java.io.InputStreamReader;
import java.io.OutputStream;
import java.net.InetAddress;
import java.net.ServerSocket;
import java.net.Socket;
import java.nio.charset.StandardCharsets;
import java.util.ArrayList;
import java.util.LinkedHashMap;
import java.util.List;
import java.util.Map;
import java.util.regex.Matcher;
import java.util.regex.Pattern;

public class OverlayService extends Service {

    public static final String EXTRA_PKG = "pkg";
    public static final String EXTRA_PID = "pid";
    public static final String EXTRA_SCRIPT = "script";

    private static final String CHANNEL_ID = "maximgimang_injektor_channel";
    private static final int BRIDGE_PORT = 27055;

    private WindowManager wm;
    private EspCanvasView espView;
    private WindowManager.LayoutParams espParams;
    private boolean espFullScreen = false;
    private volatile float currentFov = 0f;
    private volatile boolean hasEspEntities = false;
    private View menuRoot;
    private WindowManager.LayoutParams menuParams;
    private com.aide.imgui.ImGuiGLSurfaceView imguiView;
    private WindowManager.LayoutParams imguiParams;
    private LinearLayout jsMenuContainer;
    private LinearLayout lootListContainer;
    private TextView lootCountTv;
    private TextView logView;
    private ScrollView logScroll;

    private final Handler mainHandler = new Handler(Looper.getMainLooper());
    private final StringBuilder logBuffer = new StringBuilder();
    private final Map<String, String> jsConfigMap = new LinkedHashMap<>();

    private String targetPkg = "";
    private int targetPid = 0;
    private String scriptPath = "";

    private Process fridaProcess;
    private Process bridgeRootProcess;
    private volatile OutputStream rootBridgeIn = null;
    private volatile OutputStream directClientOut = null;
    private ServerSocket bridgeServer;
    private volatile boolean running = true;

    @Override
    public IBinder onBind(Intent intent) {
        return null;
    }

    @Override
    public void onCreate() {
        super.onCreate();
        startForegroundNotification();
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.M
                && checkSelfPermission(android.Manifest.permission.INTERNET) != android.content.pm.PackageManager.PERMISSION_GRANTED) {
            appendLog("[WARN] Izin INTERNET tidak ditemukan di APK! Rebuild & reinstall APK.");
        }
        ensureAccessibilityOverlaySync();
        ModAccessibilityService acc = ModAccessibilityService.instance;
        wm = (WindowManager) (acc != null ? acc.getSystemService(WINDOW_SERVICE) : getSystemService(WINDOW_SERVICE));
        setupEspLayer();
        setupMenuLayer();
        appendLog("[Overlay] WindowType=" + (acc != null ? "ACCESSIBILITY(2032)" : "APP_OVERLAY(2038)"));
        ModAccessibilityService.onConnectedCallback = new Runnable() {
            @Override
            public void run() {
                uiHandler.post(new Runnable() {
                    @Override
                    public void run() {
                        reattachToAccessibilityWm();
                    }
                });
            }
        };
        startBridgeServer();
    }

    private void reattachToAccessibilityWm() {
        ModAccessibilityService acc = ModAccessibilityService.instance;
        if (acc == null) return;
        WindowManager accWm = (WindowManager) acc.getSystemService(WINDOW_SERVICE);
        if (accWm == null || accWm == wm) return;
        try {
            if (espView != null && wm != null) wm.removeViewImmediate(espView);
            if (menuRoot != null && wm != null) wm.removeViewImmediate(menuRoot);
        } catch (Exception ignored) {}
        wm = accWm;
        int t = WindowManager.LayoutParams.TYPE_ACCESSIBILITY_OVERLAY;
        if (espParams != null && espView != null) {
            espParams.type = t;
            try { wm.addView(espView, espParams); } catch (Exception ignored) {}
        }
        if (imguiParams != null && imguiView != null) {
            try { wm.removeView(imguiView); } catch (Exception ignored) {}
            imguiParams.type = t;
            try { wm.addView(imguiView, imguiParams); } catch (Exception ignored) {}
        }
        if (menuParams != null && menuRoot != null) {
            try { wm.removeView(menuRoot); } catch (Exception ignored) {}
            menuParams.type = t;
            try { wm.addView(menuRoot, menuParams); } catch (Exception ignored) {}
        }
        appendLog("[Overlay] Upgraded to ACCESSIBILITY(2032)");
    }

    private void ensureAccessibilityOverlaySync() {
        if (ModAccessibilityService.instance != null) return;
        try {
            String svc = getPackageName() + "/.ModAccessibilityService";
            String cmd = "CUR=$(settings get secure enabled_accessibility_services 2>/dev/null); "
                    + "case \"$CUR\" in *\"" + svc + "\"*) ;; "
                    + "''|null) settings put secure enabled_accessibility_services '" + svc + "' ;; "
                    + "*) settings put secure enabled_accessibility_services \"$CUR:" + svc + "\" ;; esac; "
                    + "settings put secure accessibility_enabled 1";
            Runtime.getRuntime().exec(new String[]{"su", "-c", cmd}).waitFor();
            for (int i = 0; i < 15 && ModAccessibilityService.instance == null; i++) {
                Thread.sleep(100);
            }
        } catch (Exception ignored) {}
    }

    private int resolveOverlayWindowType() {
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.LOLLIPOP_MR1 && ModAccessibilityService.instance != null) {
            return WindowManager.LayoutParams.TYPE_ACCESSIBILITY_OVERLAY;
        }
        return Build.VERSION.SDK_INT >= Build.VERSION_CODES.O
                ? WindowManager.LayoutParams.TYPE_APPLICATION_OVERLAY
                : WindowManager.LayoutParams.TYPE_PHONE;
    }

    @Override
    public int onStartCommand(Intent intent, int flags, int startId) {
        if (intent != null) {
            targetPkg = intent.getStringExtra(EXTRA_PKG);
            targetPid = intent.getIntExtra(EXTRA_PID, 0);
            scriptPath = intent.getStringExtra(EXTRA_SCRIPT);
            if (targetPkg == null) targetPkg = "";
            if (scriptPath == null) scriptPath = "";
            loadJsConfigMenu();
            launchAndInject();
        }
        return START_STICKY;
    }

    private void startForegroundNotification() {
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.O) {
            NotificationChannel ch = new NotificationChannel(
                    CHANNEL_ID, "MaximGimang Injektor", NotificationManager.IMPORTANCE_LOW);
            NotificationManager nm = (NotificationManager) getSystemService(NOTIFICATION_SERVICE);
            if (nm != null) nm.createNotificationChannel(ch);
        }
        Notification.Builder nb = Build.VERSION.SDK_INT >= Build.VERSION_CODES.O
                ? new Notification.Builder(this, CHANNEL_ID)
                : new Notification.Builder(this);
        nb.setContentTitle("MaximGimang Injektor")
          .setContentText("Bridge port 127.0.0.1:" + BRIDGE_PORT)
          .setSmallIcon(android.R.drawable.ic_menu_manage);
        startForeground(101, nb.build());
    }

    private int dp(int v) {
        return Math.round(v * getResources().getDisplayMetrics().density);
    }

    private GradientDrawable roundedBg(int fillColor, int strokeColor, int radiusDp) {
        GradientDrawable gd = new GradientDrawable();
        gd.setColor(fillColor);
        gd.setCornerRadius(dp(radiusDp));
        if (strokeColor != 0) gd.setStroke(dp(1), strokeColor);
        return gd;
    }

    private void setupEspLayer() {
        espView = new EspCanvasView(this);
        int type = resolveOverlayWindowType();
        espParams = new WindowManager.LayoutParams(
                WindowManager.LayoutParams.MATCH_PARENT,
                dp(34),
                type,
                WindowManager.LayoutParams.FLAG_NOT_FOCUSABLE
                        | WindowManager.LayoutParams.FLAG_NOT_TOUCHABLE
                        | WindowManager.LayoutParams.FLAG_LAYOUT_IN_SCREEN
                        | WindowManager.LayoutParams.FLAG_LAYOUT_NO_LIMITS,
                PixelFormat.TRANSLUCENT
        );
        espParams.gravity = Gravity.TOP | Gravity.LEFT;
        espParams.alpha = 0.78f;
        espFullScreen = false;
        if (Build.VERSION.SDK_INT >= 28) {
            espParams.layoutInDisplayCutoutMode = WindowManager.LayoutParams.LAYOUT_IN_DISPLAY_CUTOUT_MODE_SHORT_EDGES;
        }
        wm.addView(espView, espParams);
    }

    private final android.os.Handler uiHandler = new android.os.Handler(android.os.Looper.getMainLooper());

    private void updateEspWindowBounds(final boolean needFullScreen) {
        if (espView == null || espParams == null || espFullScreen == needFullScreen) return;
        espFullScreen = needFullScreen;
        uiHandler.post(new Runnable() {
            @Override
            public void run() {
                if (espView == null || espParams == null) return;
                espParams.height = needFullScreen ? WindowManager.LayoutParams.MATCH_PARENT : dp(34);
                try { wm.updateViewLayout(espView, espParams); } catch (Exception ignored) {}
            }
        });
    }

    private void setupMenuLayer() {
        int type = resolveOverlayWindowType();

        menuParams = new WindowManager.LayoutParams(
                WindowManager.LayoutParams.WRAP_CONTENT,
                WindowManager.LayoutParams.WRAP_CONTENT,
                type,
                WindowManager.LayoutParams.FLAG_NOT_FOCUSABLE,
                PixelFormat.TRANSLUCENT
        );
        menuParams.gravity = Gravity.TOP | Gravity.LEFT;
        menuParams.x = dp(16);
        menuParams.y = dp(90);
        menuParams.alpha = 0.78f;

        FrameLayout root = new FrameLayout(this);
        LinearLayout wrapper = new LinearLayout(this);
        wrapper.setOrientation(LinearLayout.VERTICAL);

        // Draggable Floating Logo ("MaximGimang")
        View pillBtn = null;
        int pillSize = -2;
        try {
            int[] logoData = com.aide.imgui.ImGuiGLSurfaceView.nativeGetLogoArgb();
            if (logoData != null && logoData.length > 2) {
                int lw = logoData[0];
                int lh = logoData[1];
                android.graphics.Bitmap bmp = android.graphics.Bitmap.createBitmap(
                        logoData, 2, lw, lw, lh, android.graphics.Bitmap.Config.ARGB_8888);
                android.widget.ImageView iv = new android.widget.ImageView(this);
                iv.setImageBitmap(bmp);
                iv.setScaleType(android.widget.ImageView.ScaleType.CENTER_CROP);
                iv.setBackground(roundedBg(0xFF0D0D10, 0xFFFFD600, 24));
                iv.setPadding(dp(3), dp(3), dp(3), dp(3));
                if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.LOLLIPOP) {
                    iv.setClipToOutline(true);
                }
                pillBtn = iv;
                pillSize = dp(48);
            }
        } catch (Throwable ignored) {}
        if (pillBtn == null) {
            Button tb = new Button(this);
            tb.setText("MAXIM");
            tb.setTextColor(Color.parseColor("#FFD600"));
            tb.setTextSize(12);
            tb.setTypeface(Typeface.DEFAULT_BOLD);
            tb.setBackground(roundedBg(0xE60D0D10, 0xFFFFD600, 18));
            pillBtn = tb;
        }
        pillBtn.setPadding(dp(14), dp(6), dp(14), dp(6));

        // ImGui-Style Dark Panel
        final LinearLayout panel = new LinearLayout(this);
        panel.setOrientation(LinearLayout.VERTICAL);
        panel.setBackground(roundedBg(0xEB0F172A, 0xFF334155, 10));
        panel.setPadding(dp(12), dp(10), dp(12), dp(10));
        panel.setVisibility(View.GONE);

        TextView title = new TextView(this);
        title.setText("MaximGimang Injektor");
        title.setTextColor(Color.parseColor("#38BDF8"));
        title.setTextSize(14);
        title.setTypeface(Typeface.DEFAULT_BOLD);
        panel.addView(title);

        // Horizontal Tab Bar (ESP | Fitur JS | TP & Loot | Log)
        final LinearLayout tabBar = new LinearLayout(this);
        tabBar.setOrientation(LinearLayout.HORIZONTAL);
        tabBar.setPadding(0, dp(6), 0, dp(6));

        final LinearLayout tabEsp = new LinearLayout(this);
        tabEsp.setOrientation(LinearLayout.VERTICAL);

        final LinearLayout tabJs = new LinearLayout(this);
        tabJs.setOrientation(LinearLayout.VERTICAL);

        final LinearLayout tabTp = new LinearLayout(this);
        tabTp.setOrientation(LinearLayout.VERTICAL);

        final LinearLayout tabLog = new LinearLayout(this);
        tabLog.setOrientation(LinearLayout.VERTICAL);

        final String[] tabNames = new String[] { "ESP", "Fitur", "TP & Loot", "Log" };
        final LinearLayout[] tabContents = new LinearLayout[] { tabEsp, tabJs, tabTp, tabLog };
        final Button[] tabBtns = new Button[4];

        final Runnable[] selectTab = new Runnable[1];
        for (int i = 0; i < 4; i++) {
            final int idx = i;
            Button tb = new Button(this);
            tb.setText(tabNames[i]);
            tb.setTextSize(10);
            tb.setTextColor(Color.WHITE);
            tb.setPadding(dp(4), 0, dp(4), 0);
            LinearLayout.LayoutParams tlp = new LinearLayout.LayoutParams(0, dp(32), 1f);
            if (i < 3) tlp.rightMargin = dp(4);
            tb.setOnClickListener(new View.OnClickListener() {
                @Override public void onClick(View v) {
                    for (int j = 0; j < 4; j++) {
                        tabContents[j].setVisibility(j == idx ? View.VISIBLE : View.GONE);
                        tabBtns[j].setBackground(roundedBg(j == idx ? 0xFF0284C7 : 0xFF1E293B, 0, 6));
                    }
                }
            });
            tabBtns[i] = tb;
            tabBar.addView(tb, tlp);
        }
        panel.addView(tabBar);

        // --- Tab 1: ESP ---
        Switch espSwitch = new Switch(this);
        espSwitch.setText("ESP WorldToScreen  ");
        espSwitch.setTextColor(Color.WHITE);
        espSwitch.setChecked(true);
        espSwitch.setOnCheckedChangeListener(new CompoundButton.OnCheckedChangeListener() {
            @Override
            public void onCheckedChanged(CompoundButton b, boolean isChecked) {
                if (espView != null) espView.setEspEnabled(isChecked);
            }
        });
        tabEsp.addView(espSwitch);

        Switch lineSwitch = new Switch(this);
        lineSwitch.setText("ESP Snaplines  ");
        lineSwitch.setTextColor(Color.WHITE);
        lineSwitch.setChecked(true);
        lineSwitch.setOnCheckedChangeListener(new CompoundButton.OnCheckedChangeListener() {
            @Override
            public void onCheckedChanged(CompoundButton b, boolean isChecked) {
                if (espView != null) espView.setSnaplinesEnabled(isChecked);
            }
        });
        tabEsp.addView(lineSwitch);

        Switch skelSwitch = new Switch(this);
        skelSwitch.setText("ESP Skeleton  ");
        skelSwitch.setTextColor(Color.WHITE);
        skelSwitch.setChecked(true);
        skelSwitch.setOnCheckedChangeListener(new CompoundButton.OnCheckedChangeListener() {
            @Override
            public void onCheckedChanged(CompoundButton b, boolean isChecked) {
                if (espView != null) espView.setSkeletonEnabled(isChecked);
            }
        });
        tabEsp.addView(skelSwitch);
        panel.addView(tabEsp);

        // --- Tab 2: Fitur JS ---
        ScrollView jsScroll = new ScrollView(this);
        jsMenuContainer = new LinearLayout(this);
        jsMenuContainer.setOrientation(LinearLayout.VERTICAL);
        jsScroll.addView(jsMenuContainer);
        tabJs.addView(jsScroll, new LinearLayout.LayoutParams(dp(260), dp(245)));
        tabJs.setVisibility(View.GONE);
        panel.addView(tabJs);

        // --- Tab 3: TP & Loot Box List ---
        LinearLayout tpRow = new LinearLayout(this);
        tpRow.setOrientation(LinearLayout.HORIZONTAL);
        tpRow.setPadding(0, dp(2), 0, dp(6));

        Button tpFwdBtn = new Button(this);
        tpFwdBtn.setText("TP Maju");
        tpFwdBtn.setTextColor(Color.WHITE);
        tpFwdBtn.setTextSize(11);
        tpFwdBtn.setBackground(roundedBg(0xFF0F766E, 0, 6));
        tpFwdBtn.setOnClickListener(new View.OnClickListener() {
            @Override
            public void onClick(View v) {
                sendCommandToJs("CMD:TP_FORWARD");
            }
        });

        Button tpTargetBtn = new Button(this);
        tpTargetBtn.setText("TP Target");
        tpTargetBtn.setTextColor(Color.WHITE);
        tpTargetBtn.setTextSize(11);
        tpTargetBtn.setBackground(roundedBg(0xFFB45309, 0, 6));
        tpTargetBtn.setOnClickListener(new View.OnClickListener() {
            @Override
            public void onClick(View v) {
                sendCommandToJs("CMD:TP_TARGET");
            }
        });

        Button tpLootBtn = new Button(this);
        tpLootBtn.setText("TP Loot");
        tpLootBtn.setTextColor(Color.WHITE);
        tpLootBtn.setTextSize(11);
        tpLootBtn.setBackground(roundedBg(0xFF1D4ED8, 0, 6));
        tpLootBtn.setOnClickListener(new View.OnClickListener() {
            @Override
            public void onClick(View v) {
                sendCommandToJs("CMD:TP_LOOT");
            }
        });

        LinearLayout.LayoutParams tlp1 = new LinearLayout.LayoutParams(0, dp(34), 1f);
        tlp1.rightMargin = dp(4);
        LinearLayout.LayoutParams tlp2 = new LinearLayout.LayoutParams(0, dp(34), 1f);
        tlp2.rightMargin = dp(4);
        LinearLayout.LayoutParams tlp3 = new LinearLayout.LayoutParams(0, dp(34), 1f);
        tpRow.addView(tpFwdBtn, tlp1);
        tpRow.addView(tpTargetBtn, tlp2);
        tpRow.addView(tpLootBtn, tlp3);
        tabTp.addView(tpRow);

        LinearLayout sortRow = new LinearLayout(this);
        sortRow.setOrientation(LinearLayout.HORIZONTAL);
        LinearLayout.LayoutParams srLp = new LinearLayout.LayoutParams(
                LinearLayout.LayoutParams.MATCH_PARENT, LinearLayout.LayoutParams.WRAP_CONTENT);
        srLp.topMargin = dp(6);

        Button autoSortBtn = new Button(this);
        autoSortBtn.setText("Auto Sort Storage");
        autoSortBtn.setTextColor(Color.WHITE);
        autoSortBtn.setTextSize(11);
        autoSortBtn.setBackground(roundedBg(0xFF047857, 0, 6));
        autoSortBtn.setOnClickListener(new View.OnClickListener() {
            @Override
            public void onClick(View v) {
                sendCommandToJs("CMD:AUTO_SORT");
            }
        });

        Button putAllBtn = new Button(this);
        putAllBtn.setText("Put All -> Crate");
        putAllBtn.setTextColor(Color.WHITE);
        putAllBtn.setTextSize(11);
        putAllBtn.setBackground(roundedBg(0xFF7C3AED, 0, 6));
        putAllBtn.setOnClickListener(new View.OnClickListener() {
            @Override
            public void onClick(View v) {
                sendCommandToJs("CMD:PUT_ALL");
            }
        });

        LinearLayout.LayoutParams asLp1 = new LinearLayout.LayoutParams(0, dp(34), 1f);
        asLp1.rightMargin = dp(4);
        LinearLayout.LayoutParams asLp2 = new LinearLayout.LayoutParams(0, dp(34), 1f);
        sortRow.addView(autoSortBtn, asLp1);
        sortRow.addView(putAllBtn, asLp2);
        tabTp.addView(sortRow, srLp);

        lootCountTv = new TextView(this);
        lootCountTv.setText("Loot Box (0) - Klik untuk TP:");
        lootCountTv.setTextColor(Color.parseColor("#FBBF24"));
        lootCountTv.setTextSize(11);
        lootCountTv.setPadding(0, 0, 0, dp(4));
        tabTp.addView(lootCountTv);

        ScrollView lootScroll = new ScrollView(this);
        lootListContainer = new LinearLayout(this);
        lootListContainer.setOrientation(LinearLayout.VERTICAL);
        lootScroll.addView(lootListContainer);
        tabTp.addView(lootScroll, new LinearLayout.LayoutParams(dp(260), dp(150)));
        tabTp.setVisibility(View.GONE);
        panel.addView(tabTp);

        // --- Tab 4: Log ---
        logScroll = new ScrollView(this);
        logView = new TextView(this);
        logView.setTextColor(Color.parseColor("#A7F3D0"));
        logView.setTextSize(10);
        logView.setTypeface(Typeface.MONOSPACE);
        logView.setText("[Overlay] Ready on 127.0.0.1:" + BRIDGE_PORT + "\n");
        logScroll.setBackground(roundedBg(0xFF020617, 0xFF1E293B, 6));
        logScroll.setPadding(dp(6), dp(6), dp(6), dp(6));
        logScroll.addView(logView);
        tabLog.addView(logScroll, new LinearLayout.LayoutParams(dp(260), dp(190)));
        tabLog.setVisibility(View.GONE);
        panel.addView(tabLog);

        // Default select Tab 0 (ESP)
        tabBtns[0].performClick();

        // Action Buttons Row
        LinearLayout btnRow = new LinearLayout(this);
        btnRow.setOrientation(LinearLayout.HORIZONTAL);
        btnRow.setPadding(0, dp(8), 0, 0);

        Button reinjectBtn = new Button(this);
        reinjectBtn.setText("Apply");
        reinjectBtn.setTextColor(Color.WHITE);
        reinjectBtn.setTextSize(11);
        reinjectBtn.setBackground(roundedBg(0xFF0284C7, 0, 6));
        reinjectBtn.setOnClickListener(new View.OnClickListener() {
            @Override
            public void onClick(View v) {
                saveJsConfigToFile();
                launchAndInject();
            }
        });

        Button stopBtn = new Button(this);
        stopBtn.setText("Stop & Close");
        stopBtn.setTextColor(Color.WHITE);
        stopBtn.setTextSize(11);
        stopBtn.setBackground(roundedBg(0xFFDC2626, 0, 6));
        stopBtn.setOnClickListener(new View.OnClickListener() {
            @Override
            public void onClick(View v) {
                stopFridaProcessAsync();
                stopSelf();
            }
        });

        LinearLayout.LayoutParams lp1 = new LinearLayout.LayoutParams(0, dp(36), 1f);
        lp1.rightMargin = dp(6);
        LinearLayout.LayoutParams lp3 = new LinearLayout.LayoutParams(0, dp(36), 1f);
        btnRow.addView(reinjectBtn, lp1);
        btnRow.addView(stopBtn, lp3);
        panel.addView(btnRow);

        wrapper.addView(pillBtn, new LinearLayout.LayoutParams(pillSize, pillSize));
        wrapper.addView(panel, new LinearLayout.LayoutParams(dp(284), -2));
        root.addView(wrapper);
        menuRoot = root;

        pillBtn.setOnTouchListener(new View.OnTouchListener() {
            private int initX, initY;
            private float startX, startY;
            private boolean moved;

            @Override
            public boolean onTouch(View v, MotionEvent ev) {
                switch (ev.getAction()) {
                    case MotionEvent.ACTION_DOWN:
                        initX = menuParams.x;
                        initY = menuParams.y;
                        startX = ev.getRawX();
                        startY = ev.getRawY();
                        moved = false;
                        return true;
                    case MotionEvent.ACTION_MOVE:
                        float dx = ev.getRawX() - startX;
                        float dy = ev.getRawY() - startY;
                        if (Math.abs(dx) > 10 || Math.abs(dy) > 10) {
                            moved = true;
                            menuParams.x = Math.max(0, Math.round(initX + dx));
                            menuParams.y = Math.max(0, Math.round(initY + dy));
                            wm.updateViewLayout(menuRoot, menuParams);
                        }
                        return true;
                    case MotionEvent.ACTION_UP:
                        if (!moved) {
                            if (imguiView != null) {
                                boolean show = imguiView.getVisibility() != View.VISIBLE;
                                com.aide.imgui.ImGuiGLSurfaceView.nativeSetMenuVisible(show);
                                imguiView.setVisibility(show ? View.VISIBLE : View.GONE);
                                if (show) imguiView.onResume();
                            } else {
                                panel.setVisibility(panel.getVisibility() == View.VISIBLE ? View.GONE : View.VISIBLE);
                            }
                        }
                        return true;
                }
                return false;
            }
        });

        wm.addView(menuRoot, menuParams);

        try {
            imguiView = new com.aide.imgui.ImGuiGLSurfaceView(this, true);
            imguiView.setVisibility(View.GONE);
            imguiParams = new WindowManager.LayoutParams(
                    WindowManager.LayoutParams.MATCH_PARENT,
                    WindowManager.LayoutParams.MATCH_PARENT,
                    resolveOverlayWindowType(),
                    WindowManager.LayoutParams.FLAG_NOT_FOCUSABLE
                            | WindowManager.LayoutParams.FLAG_LAYOUT_IN_SCREEN,
                    PixelFormat.TRANSLUCENT);
            wm.addView(imguiView, imguiParams);
            // Keep floating Maxim logo on top of imguiView so tapping it minimizes/opens the menu
            try { wm.removeView(menuRoot); wm.addView(menuRoot, menuParams); } catch (Exception ignored) {}
            startImGuiEventPoller();
        } catch (Throwable t) {
            imguiView = null;
            appendLog("[WARN] ImGui fallback ke menu standar: " + t.getMessage());
        }
    }

    private void startImGuiEventPoller() {
        mainHandler.postDelayed(new Runnable() {
            private boolean wasGameMinimized = false;
            @Override
            public void run() {
                if (!running) return;
                // Auto-hide overlay when game is minimized, show again when game returns
                String fg = ModAccessibilityService.currentForegroundPkg;
                if (targetPkg != null && !targetPkg.isEmpty() && fg != null && !fg.isEmpty()) {
                    boolean inGameOrApp = fg.equals(targetPkg) || fg.equals(getPackageName());
                    if (!inGameOrApp && !wasGameMinimized) {
                        wasGameMinimized = true;
                        if (menuRoot != null) menuRoot.setVisibility(View.GONE);
                        if (imguiView != null) imguiView.setVisibility(View.GONE);
                        if (espView != null) espView.setVisibility(View.GONE);
                    } else if (inGameOrApp && wasGameMinimized) {
                        wasGameMinimized = false;
                        if (menuRoot != null) menuRoot.setVisibility(View.VISIBLE);
                        if (espView != null) espView.setVisibility(View.VISIBLE);
                    }
                }
                try {
                    String evs = com.aide.imgui.ImGuiGLSurfaceView.nativePollEvents();
                    if (evs != null && !evs.isEmpty()) {
                        for (String ev : evs.split("\n")) {
                            if (ev.equals("MINIMIZE")) {
                                if (imguiView != null) imguiView.setVisibility(View.GONE);
                            } else if (ev.equals("STOP")) {
                                stopFridaProcessAsync();
                                stopSelf();
                            } else if (ev.equals("APPLY")) {
                                StringBuilder batch = new StringBuilder("CMD:BATCH:");
                                boolean first = true;
                                for (Map.Entry<String, String> e : jsConfigMap.entrySet()) {
                                    if (!first) batch.append(";");
                                    batch.append(e.getKey()).append("=").append(e.getValue());
                                    first = false;
                                }
                                sendCommandToJs(batch.toString());
                            } else if (ev.startsWith("ESP_SNAPLINES=")) {
                                if (espView != null) espView.setSnaplinesEnabled("true".equals(ev.substring(14)));
                            } else if (ev.startsWith("ESP_SKELETON=")) {
                                if (espView != null) espView.setSkeletonEnabled("true".equals(ev.substring(13)));
                            } else if (ev.startsWith("SET:")) {
                                String rest = ev.substring(4);
                                int eq = rest.indexOf('=');
                                if (eq > 0) {
                                    String k = rest.substring(0, eq);
                                    String v = rest.substring(eq + 1);
                                    jsConfigMap.put(k, v);
                                    if (k.equals("ESP_OVERLAY") && espView != null) {
                                        espView.setEspEnabled("true".equals(v));
                                    }
                                    sendCommandToJs("CMD:SET:" + k + "=" + v);
                                }
                            }
                        }
                    }
                } catch (Throwable ignored) {}
                mainHandler.postDelayed(this, 100);
            }
        }, 100);
    }

    private String readFileText(String path) {
        if (path == null || path.isEmpty()) return "";
        try {
            File f = new File(path);
            if (f.exists() && f.canRead()) {
                byte[] buf = new byte[8192];
                java.io.ByteArrayOutputStream bos = new java.io.ByteArrayOutputStream();
                FileInputStream fis = new FileInputStream(f);
                int n;
                while ((n = fis.read(buf)) > 0) {
                    bos.write(buf, 0, n);
                }
                fis.close();
                if (bos.size() > 0) {
                    return new String(bos.toByteArray(), StandardCharsets.UTF_8);
                }
            }
        } catch (Exception ignored) {
        }
        try {
            Process p = Runtime.getRuntime().exec(new String[]{"su", "-c", "cat '" + path.replace("'", "'\\''") + "'"});
            java.io.InputStream is = p.getInputStream();
            byte[] buf = new byte[8192];
            java.io.ByteArrayOutputStream bos = new java.io.ByteArrayOutputStream();
            int n;
            while ((n = is.read(buf)) > 0) {
                bos.write(buf, 0, n);
            }
            p.waitFor();
            return new String(bos.toByteArray(), StandardCharsets.UTF_8);
        } catch (Exception e) {
            return "";
        }
    }

    private void loadJsConfigMenu() {
        jsConfigMap.clear();
        String tmpContent = "";
        if (scriptPath.endsWith(".so")) {
            if (scriptPath.toLowerCase().contains("sausage")) {
                jsConfigMap.put("ESP_OVERLAY", "true");
                jsConfigMap.put("NO_RECOIL", "true");
                jsConfigMap.put("AIM_ASSIST", "true");
                jsConfigMap.put("AIM_FOV", "0.25");
                jsConfigMap.put("AIM_SMOOTH", "0.35");
            } else if (scriptPath.toLowerCase().contains("polygun")) {
                jsConfigMap.put("ESP_OVERLAY", "true");
                jsConfigMap.put("NO_RECOIL", "true");
                jsConfigMap.put("AIM_ASSIST", "true");
                jsConfigMap.put("AUTO_HS", "true");
                jsConfigMap.put("BIG_HEAD", "true");
                jsConfigMap.put("UNLI_AMMO", "true");
                jsConfigMap.put("ENEMY_CANT_HIT", "true");
                jsConfigMap.put("SKIP_ADS", "true");
                jsConfigMap.put("AIM_FOV", "0.25");
                jsConfigMap.put("AIM_SMOOTH", "0.35");
            } else if (scriptPath.toLowerCase().contains("lastisle")) {
                jsConfigMap.put("ESP_OVERLAY", "true");
                jsConfigMap.put("ESP_SHOW_TEAMMATE", "false");
                jsConfigMap.put("AIM_ASSIST", "true");
                jsConfigMap.put("AIM_LOCK", "true");
                jsConfigMap.put("AIM_FOV", "0.25");
                jsConfigMap.put("AIM_SMOOTH", "1.0");
                jsConfigMap.put("TP_DISTANCE", "15.0");
                jsConfigMap.put("NO_RECOIL", "true");
                jsConfigMap.put("ANTI_FALL_DAMAGE", "true");
                jsConfigMap.put("UNDERWATER_MOVE", "false");
                jsConfigMap.put("INFINITE_FUEL", "false");
                jsConfigMap.put("FAST_GATHER", "true");
                jsConfigMap.put("NOCLIP_WALL", "false");
                jsConfigMap.put("PLACE_EVERYWHERE", "false");
            } else if (scriptPath.toLowerCase().contains("survivallast")) {
                jsConfigMap.put("MULTIPLE_DMG", "true");
                jsConfigMap.put("DAMAGE_MULT", "10.0");
                jsConfigMap.put("GOD_MODE", "true");
                jsConfigMap.put("INF_DURABLE", "true");
                jsConfigMap.put("INF_STAMINA", "true");
                jsConfigMap.put("SKIP_ADS", "true");
                jsConfigMap.put("GHOST_MODE", "true");
                jsConfigMap.put("SPEED_HACK", "true");
                jsConfigMap.put("SPEED_MULT", "1.6");
                jsConfigMap.put("NO_COOLDOWN", "true");
                jsConfigMap.put("AUTO_SORT", "true");
            } else if (scriptPath.toLowerCase().contains("luvplace")) {
                jsConfigMap.put("AUTO_FILL_NOTES", "true");
                jsConfigMap.put("ALWAYS_PERFECT", "true");
                jsConfigMap.put("LEGIT_MODE", "true");
                jsConfigMap.put("PURE_PERFECT", "true");
                jsConfigMap.put("ROYAL_PERFECT", "false");
                jsConfigMap.put("NO_REVERSE", "true");
                jsConfigMap.put("ALWAYS_FEVER", "true");
                jsConfigMap.put("PUZZLE_AUTO_SOLVE", "true");
                jsConfigMap.put("SKIP_ADS", "true");
                jsConfigMap.put("AUTO_STAGE", "true");
            } else if (scriptPath.toLowerCase().contains("greedgame")) {
                jsConfigMap.put("ESP_OVERLAY", "true");
                jsConfigMap.put("ESP_PLAYER", "true");
                jsConfigMap.put("ESP_LOOT", "true");
                jsConfigMap.put("ESP_MAX_DISTANCE", "120.0");
                jsConfigMap.put("AIM_ASSIST", "false");
                jsConfigMap.put("AUTO_HS", "true");
                jsConfigMap.put("AIM_FOV", "0.25");
                jsConfigMap.put("AIM_SMOOTH", "0.35");
                jsConfigMap.put("SPEED_HACK", "false");
                jsConfigMap.put("SPEED_MULT", "1.5");
                jsConfigMap.put("NO_FOG", "true");
                jsConfigMap.put("ANTI_STEALTH", "true");
                jsConfigMap.put("NO_SHAKE", "true");
                jsConfigMap.put("CAM_ZOOM", "false");
                jsConfigMap.put("CAM_DIST", "6.0");
                jsConfigMap.put("CAM_FOV", "70.0");
                jsConfigMap.put("NO_COOLDOWN", "true");
                jsConfigMap.put("FAST_LOOT", "true");
            } else if (scriptPath.toLowerCase().contains("ffmax")) {
                jsConfigMap.put("ANOGS_BYPASS", "true");
            } else if (scriptPath.toLowerCase().contains("lonsea")) {
                jsConfigMap.put("ESP_OVERLAY", "true");
                jsConfigMap.put("ESP_MONSTER", "true");
                jsConfigMap.put("ESP_CHEST", "true");
                jsConfigMap.put("ESP_PLAYER", "false");
                jsConfigMap.put("ESP_MAX_DISTANCE", "150.0");
                jsConfigMap.put("SKIP_CUTSCENE", "true");
                jsConfigMap.put("SKIP_DIALOG", "true");
                jsConfigMap.put("AUTO_QUEST", "false");
                jsConfigMap.put("NO_CD", "true");
                jsConfigMap.put("GOD_MODE", "true");
                jsConfigMap.put("SPEED_HACK", "false");
                jsConfigMap.put("SPEED_MULT", "1.8");
                jsConfigMap.put("MULTIPLE_DMG", "true");
                jsConfigMap.put("DAMAGE_MULT", "5.0");
            } else if (scriptPath.toLowerCase().contains("gridpunk")) {
                jsConfigMap.put("ESP_OVERLAY", "true");
                jsConfigMap.put("ESP_PLAYER", "true");
                jsConfigMap.put("ESP_SKIP_TEAM", "true");
                jsConfigMap.put("ESP_MAX_DISTANCE", "120.0");
                jsConfigMap.put("AIM_ASSIST", "true");
                jsConfigMap.put("AIM_FOV", "0.30");
                jsConfigMap.put("AIM_MAX_DIST", "45.0");
                jsConfigMap.put("FIRE_SPEED", "true");
                jsConfigMap.put("FIRE_MULT", "2.0");
                jsConfigMap.put("MULTIPLE_DMG", "true");
                jsConfigMap.put("DAMAGE_MULT", "2.0");
                jsConfigMap.put("SKIP_ADS", "true");
                jsConfigMap.put("ANTI_REPORT", "true");
                jsConfigMap.put("UNLI_ENERGY", "true");
                jsConfigMap.put("UNLI_KEY_CASH", "true");
            } else if (scriptPath.toLowerCase().contains("mechlegion")) {
                jsConfigMap.put("ESP_OVERLAY", "true");
                jsConfigMap.put("ESP_PLAYER", "true");
                jsConfigMap.put("ESP_SKIP_TEAM", "true");
                jsConfigMap.put("ESP_MAX_DISTANCE", "200.0");
                jsConfigMap.put("AIM_ASSIST", "true");
                jsConfigMap.put("AIM_FOV", "0.30");
                jsConfigMap.put("FIRE_SPEED", "true");
                jsConfigMap.put("FIRE_MULT", "2.0");
                jsConfigMap.put("FAST_RELOAD", "true");
                jsConfigMap.put("RELOAD_MULT", "3.0");
                jsConfigMap.put("MULTIPLE_DMG", "true");
                jsConfigMap.put("DAMAGE_MULT", "2.0");
                jsConfigMap.put("SKIP_ADS", "true");
                jsConfigMap.put("ANTI_REPORT", "true");
                jsConfigMap.put("NO_SPEND_CASH", "true");
            } else if (scriptPath.toLowerCase().contains("herostrike")) {
                jsConfigMap.put("ESP_OVERLAY", "true");
                jsConfigMap.put("ESP_PLAYER", "true");
                jsConfigMap.put("ESP_SKIP_TEAM", "true");
                jsConfigMap.put("ESP_MAX_DISTANCE", "120.0");
                jsConfigMap.put("AIM_ASSIST", "true");
                jsConfigMap.put("AIM_FOV", "0.45");
                jsConfigMap.put("CAM_FOV", "75.0");
                jsConfigMap.put("FIRE_SPEED", "true");
                jsConfigMap.put("FIRE_MULT", "2.0");
                jsConfigMap.put("MULTIPLE_DMG", "true");
                jsConfigMap.put("DAMAGE_MULT", "2.0");
                jsConfigMap.put("FAST_RELOAD", "true");
                jsConfigMap.put("RELOAD_MULT", "3.0");
                jsConfigMap.put("SKIP_ADS", "true");
                jsConfigMap.put("ANTI_REPORT", "true");
            } else if (scriptPath.toLowerCase().contains("survivalrpg")) {
                jsConfigMap.put("ESP_OVERLAY", "true");
                jsConfigMap.put("ESP_MAX_DISTANCE", "100.0");
                jsConfigMap.put("MULTIDMG", "true");
                jsConfigMap.put("DAMAGE_MULT", "10.0");
                jsConfigMap.put("FAST_ATTACK", "true");
                jsConfigMap.put("ATTACK_RANGE", "true");
                jsConfigMap.put("NO_ATK_HUNGER", "true");
                jsConfigMap.put("CRIT_BOOST", "true");
                jsConfigMap.put("UNLI_DURABLE", "true");
                jsConfigMap.put("GOD_MODE", "false");
                jsConfigMap.put("FAST_LOOT", "false");
                jsConfigMap.put("FAST_MOVE", "false");
                jsConfigMap.put("FAST_CRAFT", "true");
                jsConfigMap.put("ONE_HIT_KILL", "false");
            } else if (scriptPath.toLowerCase().contains("cos") || scriptPath.toLowerCase().contains("survival")) {
                jsConfigMap.put("ESP_OVERLAY", "true");
                jsConfigMap.put("ESP_MAX_DISTANCE", "120.0");
                jsConfigMap.put("FAST_GATHER", "true");
                jsConfigMap.put("FAST_LOOT", "true");
                jsConfigMap.put("MULTIPLE_DMG", "true");
                jsConfigMap.put("DAMAGE_MULT", "5.0");
                jsConfigMap.put("INF_STAMINA", "true");
                jsConfigMap.put("INF_DURABLE", "true");
                jsConfigMap.put("GOD_MODE", "false");
                jsConfigMap.put("SKIP_ADS", "true");
            } else if (scriptPath.toLowerCase().contains("guardians")) {
                jsConfigMap.put("ESP_OVERLAY", "true");
                jsConfigMap.put("ESP_PLAYER", "true");
                jsConfigMap.put("ESP_NPC", "false");
                jsConfigMap.put("ESP_MAX_DISTANCE", "150.0");
                jsConfigMap.put("NO_CD", "true");
                jsConfigMap.put("NO_DAMAGE", "true");
                jsConfigMap.put("CAM_FOV", "65.0");
                jsConfigMap.put("ALWAYS_CRIT", "true");
                jsConfigMap.put("ATK_SPEED", "true");
                jsConfigMap.put("ATK_SPEED_MULT", "2.5");
                jsConfigMap.put("SPEED_HACK", "true");
                jsConfigMap.put("SPEED_MULT", "1.25");
                jsConfigMap.put("MULTIPLE_DMG", "true");
                jsConfigMap.put("DAMAGE_MULT", "10.0");
                jsConfigMap.put("EVADE_BOOST", "true");
                jsConfigMap.put("HP_REGEN_BOOST", "true");
                jsConfigMap.put("UNLI_GUARDIAN", "true");
                jsConfigMap.put("LUCK_DROP_BOOST", "true");
            } else if (scriptPath.toLowerCase().contains("crgame")) {
                jsConfigMap.put("AUTO_SHOOT_GOAL", "true");
                jsConfigMap.put("UNLI_STAMINA_SKILL", "true");
                jsConfigMap.put("UNLI_SPRINT", "true");
            } else if (scriptPath.toLowerCase().contains("aov")) {
                jsConfigMap.put("ESP_OVERLAY", "true");
                jsConfigMap.put("ESP_SKIP_TEAM", "true");
                jsConfigMap.put("ESP_MAX_DISTANCE", "200.0");
                jsConfigMap.put("MAPHACK", "true");
                jsConfigMap.put("CAM_ZOOM", "true");
                jsConfigMap.put("CAM_ZOOM_RATE", "1.5");
            } else if (scriptPath.toLowerCase().contains("hok")) {
                jsConfigMap.put("MAPHACK", "true");
                jsConfigMap.put("CAM_ZOOM", "true");
                jsConfigMap.put("CAM_ZOOM_RATE", "1.5");
            } else if (scriptPath.toLowerCase().contains("libtool")) {
                if (targetPkg != null && targetPkg.toLowerCase().contains("crgame")) {
                    jsConfigMap.put("AUTO_SHOOT_GOAL", "true");
                    jsConfigMap.put("UNLI_STAMINA_SKILL", "true");
                    jsConfigMap.put("UNLI_SPRINT", "true");
                } else {
                    jsConfigMap.put("ESP_OVERLAY", "true");
                    jsConfigMap.put("ESP_MAX_DISTANCE", "100.0");
                    jsConfigMap.put("MULTIDMG", "true");
                    jsConfigMap.put("DAMAGE_MULT", "10.0");
                    jsConfigMap.put("FAST_ATTACK", "true");
                    jsConfigMap.put("ATTACK_RANGE", "true");
                    jsConfigMap.put("NO_ATK_HUNGER", "true");
                    jsConfigMap.put("CRIT_BOOST", "true");
                    jsConfigMap.put("UNLI_DURABLE", "true");
                    jsConfigMap.put("GOD_MODE", "false");
                    jsConfigMap.put("FAST_LOOT", "false");
                    jsConfigMap.put("FAST_MOVE", "false");
                    jsConfigMap.put("FAST_CRAFT", "true");
                    jsConfigMap.put("ONE_HIT_KILL", "false");
                }
            }
        } else {
            tmpContent = readFileText(scriptPath);
            Matcher blockM = Pattern.compile("const\\s+CONFIG\\s*=\\s*\\{([\\s\\S]*?)\\};").matcher(tmpContent);
            if (blockM.find()) {
                String block = blockM.group(1);
                Matcher itemM = Pattern.compile("([A-Z0-9_]+)\\s*:\\s*(true|false|[0-9]+(?:\\.[0-9]+)?)").matcher(block);
                while (itemM.find()) {
                    jsConfigMap.put(itemM.group(1), itemM.group(2));
                }
            }
        }
        final String content = tmpContent;

        mainHandler.post(new Runnable() {
            @Override
            public void run() {
                if (jsMenuContainer == null) return;
                jsMenuContainer.removeAllViews();
                if (jsConfigMap.isEmpty()) {
                    TextView empty = new TextView(OverlayService.this);
                    String name = scriptPath.isEmpty() ? "(kosong)" : new File(scriptPath).getName();
                    empty.setText("(Tidak ada CONFIG di " + name + ", len=" + content.length() + ")");
                    empty.setTextColor(Color.parseColor("#94A3B8"));
                    empty.setTextSize(11);
                    jsMenuContainer.addView(empty);
                    return;
                }

                if (scriptPath.toLowerCase().contains("ffmax")) {
                    Button resetGuestBtn = new Button(OverlayService.this);
                    resetGuestBtn.setText("Reset Guest (1x)");
                    resetGuestBtn.setTextColor(Color.WHITE);
                    resetGuestBtn.setTextSize(11);
                    resetGuestBtn.setBackground(roundedBg(0xFFDC2626, 0, 6));
                    resetGuestBtn.setOnClickListener(new View.OnClickListener() {
                        @Override
                        public void onClick(View v) {
                            sendCommandToJs("CMD:RESET_GUEST");
                        }
                    });
                    LinearLayout.LayoutParams rgLp = new LinearLayout.LayoutParams(
                            LinearLayout.LayoutParams.MATCH_PARENT, dp(36));
                    rgLp.bottomMargin = dp(6);
                    jsMenuContainer.addView(resetGuestBtn, rgLp);
                }

                try {
                    com.aide.imgui.ImGuiGLSurfaceView.nativeClearConfig();
                    for (Map.Entry<String, String> e : jsConfigMap.entrySet()) {
                        com.aide.imgui.ImGuiGLSurfaceView.nativePutConfig(e.getKey(), e.getValue());
                    }
                } catch (Throwable ignored) {}

                for (final Map.Entry<String, String> entry : jsConfigMap.entrySet()) {
                    final String key = entry.getKey();
                    final String val = entry.getValue();
                    if ("true".equals(val) || "false".equals(val)) {
                        Switch sw = new Switch(OverlayService.this);
                        sw.setText(key + "  ");
                        sw.setTextColor(Color.WHITE);
                        sw.setTextSize(11);
                        sw.setChecked("true".equals(val));
                        sw.setOnCheckedChangeListener(new CompoundButton.OnCheckedChangeListener() {
                            @Override
                            public void onCheckedChanged(CompoundButton b, boolean isChecked) {
                                jsConfigMap.put(key, isChecked ? "true" : "false");
                                sendCommandToJs("CMD:SET:" + key + "=" + (isChecked ? "true" : "false"));
                            }
                        });
                        jsMenuContainer.addView(sw);
                    } else {
                        final TextView numLabel = new TextView(OverlayService.this);
                        numLabel.setText(key + ": " + val);
                        numLabel.setTextColor(Color.parseColor("#E2E8F0"));
                        numLabel.setTextSize(11);
                        numLabel.setPadding(0, dp(4), 0, 0);
                        jsMenuContainer.addView(numLabel);

                        double parsed = 1.0;
                        try { parsed = Double.parseDouble(val); } catch (Exception ignored) {}

                        final boolean isSpeed = key.contains("SPEED") || key.contains("ZOOM");
                        final boolean isFrac = !isSpeed && (key.contains("FOV") || key.contains("SMOOTH") || parsed <= 1.0);
                        final boolean isDist = !isFrac && !isSpeed && key.contains("DISTANCE");
                        final double minVal = isFrac ? 0.05 : (key.contains("ZOOM") ? 1.0 : (isSpeed ? 0.5 : (isDist ? 20.0 : 0.5)));
                        final double stepVal = isFrac ? 0.01 : (isSpeed ? 0.1 : (isDist ? 10.0 : 0.5));
                        final int maxSteps = isFrac ? 95 : (key.contains("ZOOM") ? 20 : (isSpeed ? 45 : (isDist ? 48 : 99)));

                        int initProg = (int) Math.round((parsed - minVal) / stepVal);
                        if (initProg < 0) initProg = 0;
                        if (initProg > maxSteps) initProg = maxSteps;

                        SeekBar sb = new SeekBar(OverlayService.this);
                        sb.setMax(maxSteps);
                        sb.setProgress(initProg);
                        sb.setOnSeekBarChangeListener(new SeekBar.OnSeekBarChangeListener() {
                            @Override
                            public void onProgressChanged(SeekBar seekBar, int progress, boolean fromUser) {
                                double v = minVal + progress * stepVal;
                                String formatted;
                                if (isFrac) {
                                    formatted = String.format(Locale.US, "%.2f", v);
                                } else if (isDist) {
                                    formatted = String.valueOf((int) Math.round(v));
                                } else {
                                    formatted = String.format(Locale.US, "%.1f", v);
                                }
                                jsConfigMap.put(key, formatted);
                                numLabel.setText(key + ": " + formatted);
                                if (fromUser && "AIM_FOV".equals(key) && espView != null) {
                                    espView.setFovRadius((float) v);
                                }
                            }
                            @Override public void onStartTrackingTouch(SeekBar seekBar) {}
                            @Override public void onStopTrackingTouch(SeekBar seekBar) {
                                String curVal = jsConfigMap.get(key);
                                if (curVal != null) {
                                    sendCommandToJs("CMD:SET:" + key + "=" + curVal);
                                }
                            }
                        });
                        LinearLayout.LayoutParams slp = new LinearLayout.LayoutParams(-1, dp(26));
                        slp.bottomMargin = dp(4);
                        jsMenuContainer.addView(sb, slp);
                    }
                }
                if (scriptPath.toLowerCase().contains("libtool")) {
                    Button btnStatus = new Button(OverlayService.this);
                    btnStatus.setText("Cek Status Bridge");
                    btnStatus.setTextColor(Color.WHITE);
                    btnStatus.setTextSize(11);
                    btnStatus.setAllCaps(false);
                    btnStatus.setBackground(roundedBg(0xFF1E293B, 0xFF334155, 6));
                    btnStatus.setOnClickListener(new View.OnClickListener() {
                        @Override public void onClick(View v) {
                            sendCommandToJs("CMD:STATUS");
                        }
                    });
                    LinearLayout.LayoutParams blp = new LinearLayout.LayoutParams(-1, dp(34));
                    blp.topMargin = dp(6);
                    jsMenuContainer.addView(btnStatus, blp);

                    Button btnDump = new Button(OverlayService.this);
                    btnDump.setText("Dump IL2CPP (Safe)");
                    btnDump.setTextColor(Color.WHITE);
                    btnDump.setTextSize(11);
                    btnDump.setAllCaps(false);
                    btnDump.setBackground(roundedBg(0xFF0F766E, 0xFF14B8A6, 6));
                    btnDump.setOnClickListener(new View.OnClickListener() {
                        @Override public void onClick(View v) {
                            appendLog("[LibToolBridge] Mengirim perintah DUMP_IL2CPP...");
                            sendCommandToJs("CMD:DUMP_IL2CPP");
                        }
                    });
                    LinearLayout.LayoutParams dlp = new LinearLayout.LayoutParams(-1, dp(34));
                    dlp.topMargin = dp(6);
                    jsMenuContainer.addView(btnDump, dlp);
                }
            }
        });
    }

    private void saveJsConfigToFile() {
        if (jsConfigMap.isEmpty() || scriptPath.isEmpty() || scriptPath.endsWith(".so") || scriptPath.startsWith("asset://")) return;
        try {
            String content = readFileText(scriptPath);
            if (content.isEmpty()) return;
            for (Map.Entry<String, String> e : jsConfigMap.entrySet()) {
                content = content.replaceAll(
                        "(" + Pattern.quote(e.getKey()) + "\\s*:\\s*)(true|false|[0-9]+(?:\\.[0-9]+)?)",
                        "$1" + e.getValue()
                );
            }
            try {
                FileOutputStream fos = new FileOutputStream(new File(scriptPath), false);
                fos.write(content.getBytes(StandardCharsets.UTF_8));
                fos.close();
                appendLog("[Config] Disimpan ke .js");
            } catch (Exception directErr) {
                String b64 = android.util.Base64.encodeToString(
                        content.getBytes(StandardCharsets.UTF_8), android.util.Base64.NO_WRAP);
                String escapedPath = scriptPath.replace("'", "'\\''");
                Process p = Runtime.getRuntime().exec(new String[]{
                        "su", "-c", "echo '" + b64 + "' | base64 -d > '" + escapedPath + "'"
                });
                int rc = p.waitFor();
                if (rc == 0) {
                    appendLog("[Config] Disimpan ke .js (root)");
                } else {
                    appendLog("[ERR] Gagal simpan config: " + directErr.getMessage());
                }
            }
        } catch (Exception e) {
            appendLog("[ERR] Gagal simpan config: " + e.getMessage());
        }
    }

    private void appendLog(final String line) {
        mainHandler.post(new Runnable() {
            @Override
            public void run() {
                if (logBuffer.length() > 4000) {
                    logBuffer.delete(0, 2000);
                }
                logBuffer.append(line).append("\n");
                try {
                    com.aide.imgui.ImGuiGLSurfaceView.nativeAppendLog(line);
                } catch (Throwable ignored) {}
                if (logView != null) {
                    logView.setText(logBuffer.toString());
                    logScroll.post(new Runnable() {
                        @Override
                        public void run() {
                            logScroll.fullScroll(View.FOCUS_DOWN);
                        }
                    });
                }
            }
        });
    }

    private void stopFridaProcessSync() {
        if (fridaProcess != null) {
            try { fridaProcess.destroy(); } catch (Exception ignored) {}
            fridaProcess = null;
        }
        try {
            Runtime.getRuntime().exec(new String[]{"su", "-c", "pkill -9 -x frida-inject 2>/dev/null; pkill -9 -x ext_reader 2>/dev/null"}).waitFor();
        } catch (Exception ignored) {}
    }

    private void stopFridaProcessAsync() {
        new Thread(new Runnable() {
            @Override
            public void run() {
                stopFridaProcessSync();
            }
        }).start();
    }

    private void extractAsset(String assetName, File dst) throws Exception {
        java.io.InputStream is = getAssets().open(assetName);
        java.io.FileOutputStream fos = new java.io.FileOutputStream(dst, false);
        byte[] buf = new byte[8192];
        int r;
        while ((r = is.read(buf)) != -1) {
            fos.write(buf, 0, r);
        }
        fos.flush();
        fos.close();
        is.close();
    }

    private void launchAndInject() {
        if (scriptPath.isEmpty() || targetPkg.isEmpty()) {
            appendLog("[Error] Pilih process & modul .so/.js dulu.");
            return;
        }
        appendLog("[Inject] Target: " + targetPkg + " (PID: " + targetPid + ")");

        new Thread(new Runnable() {
            @Override
            public void run() {
                try {
                    // Kill previous frida-inject synchronously BEFORE starting new one!
                    stopFridaProcessSync();
                    Thread.sleep(200);

                    String cmd;
                    if (scriptPath.toLowerCase().contains("libtool")) {
                        if (scriptPath.startsWith("asset://")) {
                            String assetName = scriptPath.substring(8);
                            File outDl = new File("/storage/emulated/0/Download/libTool.so");
                            try {
                                extractAsset(assetName, outDl);
                                appendLog("[LibToolBridge] Extracted ke: " + outDl.getAbsolutePath());
                            } catch (Exception ex) {
                                File fallback = new File(getFilesDir(), "libTool.so");
                                extractAsset(assetName, fallback);
                                appendLog("[LibToolBridge] Extracted ke: " + fallback.getAbsolutePath());
                            }
                        }
                        appendLog("[LibToolBridge] Mode Jembatan aktif (no-inject).");
                        appendLog("[LibToolBridge] Taruh libTool.so ke folder lib loader Multi Space, lalu buka game.");
                        appendLog("[LibToolBridge] Menunggu koneksi di 127.0.0.1:" + BRIDGE_PORT + "...");
                        return;
                    } else if (scriptPath.toLowerCase().contains("ffmax_ext") || scriptPath.toLowerCase().contains("oxide_ext") || scriptPath.toLowerCase().contains("guardians_ext") || scriptPath.toLowerCase().contains("crgame_ext") || scriptPath.toLowerCase().contains("aov_ext") || scriptPath.toLowerCase().contains("hok_ext") || scriptPath.toLowerCase().contains("survivalrpg_ext")) {
                        String modSrc = scriptPath;
                        if (scriptPath.startsWith("asset://")) {
                            String assetName = scriptPath.substring(8);
                            File modFile = new File(getFilesDir(), "ext_reader");
                            extractAsset(assetName, modFile);
                            modSrc = modFile.getAbsolutePath();
                        }
                        String prep = "setenforce 0 2>/dev/null; "
                                + "cp \"" + modSrc + "\" /data/local/tmp/ext_reader && chmod 755 /data/local/tmp/ext_reader; ";
                        if (targetPid > 0) {
                            cmd = prep + "/data/local/tmp/ext_reader " + targetPid;
                        } else {
                            cmd = prep + "monkey -p " + targetPkg + " -c android.intent.category.LAUNCHER 1 >/dev/null 2>&1; "
                                    + "P=''; i=0; "
                                    + "while [ $i -lt 40 ] && [ -z \"$P\" ]; do "
                                    + "for cand in $(pidof " + targetPkg + " 2>/dev/null); do "
                                    + "if grep -q libil2cpp.so /proc/$cand/maps 2>/dev/null; then P=$cand; break; fi; "
                                    + "done; [ -z \"$P\" ] && sleep 0.5; i=$((i+1)); done; "
                                    + "[ -z \"$P\" ] && P=$(pidof -s " + targetPkg + " 2>/dev/null); "
                                    + "sleep 1; /data/local/tmp/ext_reader $P";
                        }
                    } else if (scriptPath.endsWith(".so")) {
                        File injFile = new File(getFilesDir(), "so_injector");
                        extractAsset("so_injector", injFile);
                        String modSrc = scriptPath;
                        if (scriptPath.startsWith("asset://")) {
                            String assetName = scriptPath.substring(8);
                            File modFile = new File(getFilesDir(), "active_mod.so");
                            extractAsset(assetName, modFile);
                            modSrc = modFile.getAbsolutePath();
                        }
                        String appCache = "/data/user/0/" + targetPkg + "/cache";
                        String prep = "setenforce 0 2>/dev/null; "
                                + "cp \"" + injFile.getAbsolutePath() + "\" /data/local/tmp/so_injector && chmod 755 /data/local/tmp/so_injector; "
                                + "cp \"" + modSrc + "\" /data/local/tmp/active_mod.so && chmod 755 /data/local/tmp/active_mod.so; ";
                        String copyToAppCache = "MOD_DST=/data/local/tmp/active_mod.so; "
                                + "if [ -d \"" + appCache + "\" ]; then "
                                + "MOD_DST=\"" + appCache + "/active_mod.so\"; "
                                + "cp /data/local/tmp/active_mod.so \"$MOD_DST\" && chmod 755 \"$MOD_DST\"; "
                                + "UID_GID=$(stat -c %u:%g \"" + appCache + "\" 2>/dev/null); [ -n \"$UID_GID\" ] && chown $UID_GID \"$MOD_DST\" 2>/dev/null; "
                                + "chcon --reference=\"" + appCache + "\" \"$MOD_DST\" 2>/dev/null; "
                                + "fi; ";
                        if (targetPid > 0) {
                            cmd = prep + copyToAppCache + "/data/local/tmp/so_injector " + targetPid + " \"$MOD_DST\"; rm -f \"$MOD_DST\" /data/local/tmp/active_mod.so 2>/dev/null";
                        } else {
                            cmd = prep + "monkey -p " + targetPkg + " -c android.intent.category.LAUNCHER 1 >/dev/null 2>&1; "
                                    + "P=''; i=0; "
                                    + "while [ $i -lt 40 ] && [ -z \"$P\" ]; do "
                                    + "for cand in $(pidof " + targetPkg + " 2>/dev/null); do "
                                    + "if grep -q libil2cpp.so /proc/$cand/maps 2>/dev/null; then P=$cand; break; fi; "
                                    + "done; [ -z \"$P\" ] && sleep 0.5; i=$((i+1)); done; "
                                    + "[ -z \"$P\" ] && P=$(pidof -s " + targetPkg + " 2>/dev/null); "
                                    + "sleep 2; " + copyToAppCache + "/data/local/tmp/so_injector $P \"$MOD_DST\"; rm -f \"$MOD_DST\" /data/local/tmp/active_mod.so 2>/dev/null";
                        }
                    } else {
                        String jsSrc = scriptPath;
                        if (scriptPath.startsWith("asset://")) {
                            String assetName = scriptPath.substring(8);
                            File jsFile = new File(getFilesDir(), "active_script.js");
                            extractAsset(assetName, jsFile);
                            jsSrc = jsFile.getAbsolutePath();
                        }
                        if (targetPid > 0) {
                            cmd = "/data/local/tmp/frida-inject -p " + targetPid + " -s \"" + jsSrc + "\"";
                        } else {
                            cmd = "monkey -p " + targetPkg + " -c android.intent.category.LAUNCHER 1 >/dev/null 2>&1; "
                                    + "while [ -z \"$(pidof " + targetPkg + ")\" ]; do sleep 0.5; done; sleep 4; "
                                    + "/data/local/tmp/frida-inject -p $(pidof " + targetPkg + ") -s \"" + jsSrc + "\"";
                        }
                    }
                    fridaProcess = Runtime.getRuntime().exec(new String[]{"su", "--mount-master", "-c", cmd});
                    final BufferedReader err = new BufferedReader(new InputStreamReader(fridaProcess.getErrorStream()));
                    new Thread(new Runnable() {
                        @Override
                        public void run() {
                            try {
                                String eLine;
                                while ((eLine = err.readLine()) != null) {
                                    appendLog("[ERR] " + eLine);
                                }
                            } catch (Exception ignored) {}
                        }
                    }).start();

                    BufferedReader br = new BufferedReader(new InputStreamReader(fridaProcess.getInputStream()));
                    String line;
                    while ((line = br.readLine()) != null) {
                        appendLog(line);
                    }
                    int exitCode = fridaProcess.waitFor();
                    appendLog("[Injector] Selesai (exit=" + exitCode + ")");
                } catch (Exception e) {
                    appendLog("[ERR] " + e.getMessage());
                }
            }
        }).start();
    }

    private void startBridgeServer() {
        new Thread(new Runnable() {
            @Override
            public void run() {
                String lastErr = "";
                while (running) {
                    try {
                        bridgeServer = new ServerSocket();
                        bridgeServer.setReuseAddress(true);
                        bridgeServer.bind(new java.net.InetSocketAddress(InetAddress.getByName("127.0.0.1"), BRIDGE_PORT), 16);
                        lastErr = "";
                        appendLog("[Bridge] Listening 127.0.0.1:" + BRIDGE_PORT);
                        while (running) {
                            final Socket client = bridgeServer.accept();
                            new Thread(new Runnable() {
                                @Override
                                public void run() {
                                    handleBridgeClient(client);
                                }
                            }).start();
                        }
                    } catch (Exception e) {
                        String msg = e.getMessage() != null ? e.getMessage() : e.toString();
                        if (!msg.equals(lastErr)) {
                            lastErr = msg;
                            appendLog("[Bridge ERR] " + msg);
                        }
                        try { if (bridgeServer != null) bridgeServer.close(); } catch (Exception ignored) {}
                        if (msg.contains("EPERM") || msg.contains("Permission denied") || e instanceof SecurityException) {
                            appendLog("[Bridge] Fallback ke RootBridge (su)...");
                            runRootBridgeFallback();
                        }
                        try { Thread.sleep(3000); } catch (InterruptedException ignored) {}
                    }
                }
            }
        }).start();
    }

    private void runRootBridgeFallback() {
        try {
            stopRootBridgeSync();
            String apkPath = getPackageCodePath().replace("'", "'\\''");
            String cmd = "if command -v app_process >/dev/null 2>&1; then "
                    + "CLASSPATH='" + apkPath + "' app_process / com.maximgimang.injektor.RootBridge " + BRIDGE_PORT + "; "
                    + "else dalvikvm -cp '" + apkPath + "' com.maximgimang.injektor.RootBridge " + BRIDGE_PORT + "; fi";
            bridgeRootProcess = Runtime.getRuntime().exec(new String[]{"su", "-c", cmd});
            rootBridgeIn = bridgeRootProcess.getOutputStream();
            final BufferedReader err = new BufferedReader(new InputStreamReader(bridgeRootProcess.getErrorStream()));
            new Thread(new Runnable() {
                @Override
                public void run() {
                    try {
                        String eLine;
                        while (running && (eLine = err.readLine()) != null) {
                            if (!eLine.trim().isEmpty()) {
                                appendLog("[RootBridge ERR] " + eLine);
                            }
                        }
                    } catch (Exception ignored) {}
                }
            }).start();

            BufferedReader br = new BufferedReader(new InputStreamReader(bridgeRootProcess.getInputStream()));
            String line;
            while (running && (line = br.readLine()) != null) {
                dispatchBridgeLine(line);
            }
        } catch (Exception ex) {
            appendLog("[RootBridge ERR] " + ex.getMessage());
        } finally {
            stopRootBridgeSync();
        }
    }

    private void stopRootBridgeSync() {
        rootBridgeIn = null;
        if (bridgeRootProcess != null) {
            try { bridgeRootProcess.destroy(); } catch (Exception ignored) {}
            bridgeRootProcess = null;
        }
        try {
            Runtime.getRuntime().exec(new String[]{"su", "-c", "pkill -f com.maximgimang.injektor.RootBridge 2>/dev/null"}).waitFor();
        } catch (Exception ignored) {}
    }

    private void sendCommandToJs(final String cmd) {
        new Thread(new Runnable() {
            @Override
            public void run() {
                try {
                    OutputStream out = rootBridgeIn != null ? rootBridgeIn : directClientOut;
                    if (out == null) {
                        appendLog("[TP] Bridge belum terhubung ke JS!");
                        return;
                    }
                    synchronized (out) {
                        out.write((cmd + "\n").getBytes(StandardCharsets.UTF_8));
                        out.flush();
                    }
                } catch (Exception e) {
                    appendLog("[TP ERR] " + e.getMessage());
                }
            }
        }).start();
    }

    private void updateLootListUi(final String lootsPayload) {
        mainHandler.post(new Runnable() {
            @Override
            public void run() {
                if (lootListContainer == null) return;
                lootListContainer.removeAllViews();
                if (lootsPayload == null || lootsPayload.trim().isEmpty()) {
                    if (lootCountTv != null) lootCountTv.setText("Loot Box (0) - Klik untuk TP:");
                    return;
                }
                String[] entries = lootsPayload.split(";");
                int count = 0;
                for (String entry : entries) {
                    if (entry.isEmpty()) continue;
                    String[] p = entry.split("\\|");
                    if (p.length < 5) continue;
                    final String name = p[0];
                    final String sx = p[1];
                    final String sy = p[2];
                    final String sz = p[3];
                    final String dist = p[4];
                    count++;
                    Button b = new Button(OverlayService.this);
                    b.setText("[" + dist + "m] " + name + " (" + sx + ", " + sy + ", " + sz + ")");
                    b.setTextColor(Color.WHITE);
                    b.setTextSize(10);
                    b.setAllCaps(false);
                    b.setBackground(roundedBg(0xFF1E293B, 0xFF334155, 6));
                    b.setOnClickListener(new View.OnClickListener() {
                        @Override public void onClick(View v) {
                            sendCommandToJs("CMD:TP_COORD:" + sx + "," + sy + "," + sz);
                        }
                    });
                    LinearLayout.LayoutParams lp = new LinearLayout.LayoutParams(-1, dp(32));
                    lp.bottomMargin = dp(4);
                    lootListContainer.addView(b, lp);
                }
                if (lootCountTv != null) {
                    lootCountTv.setText("Loot Box (" + count + ") - Klik untuk TP:");
                }
            }
        });
    }

    private void dispatchBridgeLine(String line) {
        if (line == null) return;
        if (line.startsWith("ESP:")) {
            applyEspJson(line.substring(4));
        } else if (line.startsWith("LOOTS:")) {
            updateLootListUi(line.substring(6));
        } else if (line.startsWith("HUD:")) {
            if (espView != null) espView.setHudText(line.substring(4));
        } else if (line.startsWith("FOV:")) {
            try {
                float fv = Float.parseFloat(line.substring(4).trim());
                currentFov = fv;
                updateEspWindowBounds(hasEspEntities || fv > 0.005f);
                if (espView != null) espView.setFovRadius(fv);
            } catch (Exception ignored) {}
        } else if (line.equals("EVENT:GAME_CLOSED")) {
            appendLog("[Bridge] Game ditutup, menghentikan overlay...");
            stopFridaProcessAsync();
            stopSelf();
        } else if (line.startsWith("LOG:")) {
            appendLog(line.substring(4));
        }
    }

    private void applyEspJson(String jsonStr) {
        try {
            JSONArray arr = new JSONArray(jsonStr);
            hasEspEntities = (arr.length() > 0);
            updateEspWindowBounds(hasEspEntities || currentFov > 0.005f);
            android.util.DisplayMetrics dm = getResources().getDisplayMetrics();
            int vw = (espView != null && espView.getWidth() > 0) ? espView.getWidth() : dm.widthPixels;
            int vh = (espView != null && espView.getHeight() > dp(60)) ? espView.getHeight() : dm.heightPixels;
            List<EspCanvasView.EspEntity> list = new ArrayList<>();
            for (int i = 0; i < arr.length(); i++) {
                JSONObject o = arr.getJSONObject(i);
                boolean norm = o.optBoolean("norm", false);
                float x = (float) o.optDouble("x", 0) * (norm ? vw : 1f);
                float y = (float) o.optDouble("y", 0) * (norm ? vh : 1f);
                float w = (float) o.optDouble("w", norm ? 0.05 : 60) * (norm ? vw : 1f);
                float h = (float) o.optDouble("h", norm ? 0.10 : 90) * (norm ? vh : 1f);
                String label = o.optString("label", "");
                int color = Color.RED;
                try { color = Color.parseColor(o.optString("color", "#EF4444")); } catch (Exception ignored) {}
                float[] bones = null;
                JSONArray bonesArr = o.optJSONArray("bones");
                if (bonesArr != null && bonesArr.length() >= 4) {
                    int len = bonesArr.length() - (bonesArr.length() % 4);
                    bones = new float[len];
                    for (int b = 0; b < len; b += 4) {
                        bones[b] = (float) bonesArr.optDouble(b, 0) * (norm ? vw : 1f);
                        bones[b + 1] = (float) bonesArr.optDouble(b + 1, 0) * (norm ? vh : 1f);
                        bones[b + 2] = (float) bonesArr.optDouble(b + 2, 0) * (norm ? vw : 1f);
                        bones[b + 3] = (float) bonesArr.optDouble(b + 3, 0) * (norm ? vh : 1f);
                    }
                }
                list.add(new EspCanvasView.EspEntity(x, y, w, h, label, color, bones));
            }
            if (espView != null) espView.setEntities(list);
        } catch (Exception ignored) {}
    }

    private void handleBridgeClient(Socket client) {
        try {
            BufferedReader br = new BufferedReader(new InputStreamReader(client.getInputStream()));
            String reqLine = br.readLine();
            if (reqLine == null) {
                client.close();
                return;
            }

            // Raw persistent line protocol: ESP:[...]\n, HUD:text\n, FOV:0.16\n, LOG:text\n, LOOTS:...\n
            if (reqLine.startsWith("ESP:") || reqLine.startsWith("HUD:") || reqLine.startsWith("FOV:") || reqLine.startsWith("LOG:") || reqLine.startsWith("LOOTS:")) {
                OutputStream out = client.getOutputStream();
                directClientOut = out;
                try {
                    StringBuilder sb = new StringBuilder();
                    synchronized (jsConfigMap) {
                        for (Map.Entry<String, String> e : jsConfigMap.entrySet()) {
                            sb.append("CMD:SET:").append(e.getKey()).append("=").append(e.getValue()).append("\n");
                        }
                    }
                    if (sb.length() > 0) {
                        synchronized (out) {
                            out.write(sb.toString().getBytes(StandardCharsets.UTF_8));
                            out.flush();
                        }
                    }
                } catch (Exception ignored) {}
                String line = reqLine;
                do {
                    dispatchBridgeLine(line);
                } while (running && (line = br.readLine()) != null);
                client.close();
                return;
            }

            // HTTP fallback
            int contentLen = 0;
            String header;
            while ((header = br.readLine()) != null && !header.isEmpty()) {
                if (header.toLowerCase().startsWith("content-length:")) {
                    contentLen = Integer.parseInt(header.substring(15).trim());
                }
            }
            String body = "";
            if (contentLen > 0) {
                char[] buf = new char[contentLen];
                int read = br.read(buf, 0, contentLen);
                if (read > 0) body = new String(buf, 0, read);
            }

            if (reqLine.contains("/esp") && !body.isEmpty()) {
                applyEspJson(body);
            } else if (reqLine.contains("/hud") && !body.isEmpty()) {
                if (espView != null) espView.setHudText(body);
            } else if (reqLine.contains("/log") && !body.isEmpty()) {
                appendLog(body);
            }

            OutputStream os = client.getOutputStream();
            byte[] resp = "HTTP/1.1 200 OK\r\nContent-Length: 2\r\n\r\nOK".getBytes();
            os.write(resp);
            os.flush();
            client.close();
        } catch (Exception ignored) {}
    }

    @Override
    public void onDestroy() {
        running = false;
        stopFridaProcessAsync();
        new Thread(new Runnable() {
            @Override
            public void run() {
                stopRootBridgeSync();
            }
        }).start();
        try { if (bridgeServer != null) bridgeServer.close(); } catch (Exception ignored) {}
        try { if (espView != null) wm.removeView(espView); } catch (Exception ignored) {}
        try { if (menuRoot != null) wm.removeView(menuRoot); } catch (Exception ignored) {}
        try {
            if (imguiView != null) {
                imguiView.shutdown();
                wm.removeView(imguiView);
            }
        } catch (Exception ignored) {}
        super.onDestroy();
    }
}
