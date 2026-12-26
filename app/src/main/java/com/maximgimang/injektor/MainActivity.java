package com.maximgimang.injektor;

import android.Manifest;
import android.app.Activity;
import android.app.AlertDialog;
import android.app.Notification;
import android.app.NotificationChannel;
import android.app.NotificationManager;
import android.content.ClipData;
import android.content.ClipboardManager;
import android.content.Intent;
import android.content.SharedPreferences;
import android.content.pm.PackageInfo;
import android.content.pm.PackageManager;
import android.database.Cursor;
import android.graphics.Color;
import android.graphics.Typeface;
import android.graphics.drawable.Drawable;
import android.graphics.drawable.GradientDrawable;
import android.net.Uri;
import android.os.Build;
import android.os.Bundle;
import android.os.Environment;
import android.provider.DocumentsContract;
import android.provider.OpenableColumns;
import android.provider.Settings;
import android.text.Editable;
import android.text.InputType;
import android.text.TextWatcher;
import android.view.Gravity;
import android.view.View;
import android.view.ViewGroup;
import android.widget.AdapterView;
import android.widget.ArrayAdapter;
import android.widget.Button;
import android.widget.EditText;
import android.widget.ImageView;
import android.widget.LinearLayout;
import android.widget.ListView;
import android.widget.ScrollView;
import android.widget.Spinner;
import android.widget.TextView;
import android.widget.Toast;

import org.json.JSONObject;

import java.io.BufferedReader;
import java.io.File;
import java.io.FileOutputStream;
import java.io.InputStream;
import java.io.InputStreamReader;
import java.io.OutputStream;
import java.net.HttpURLConnection;
import java.net.URL;
import java.nio.charset.StandardCharsets;
import java.security.MessageDigest;
import java.util.ArrayList;
import java.util.LinkedHashMap;
import java.util.List;
import java.util.Map;

public class MainActivity extends Activity {

    private static final int REQ_BROWSE_JS = 200;

    private static class ProcItem {
        final int pid;
        final String pkg;

        ProcItem(int pid, String pkg) {
            this.pid = pid;
            this.pkg = pkg;
        }

        @Override
        public String toString() {
            return pid > 0 ? ("[PID " + pid + "] " + pkg) : ("[Launch] " + pkg);
        }
    }

    private TextView rootStatusText;
    private EditText searchInput;
    private ListView procListView;
    private Spinner scriptSpinner;
    private TextView selectedText;

    private final List<ProcItem> allProcs = new ArrayList<>();
    private final List<ProcItem> filteredProcs = new ArrayList<>();
    private ArrayAdapter<ProcItem> procAdapter;

    private final List<String> scriptPaths = new ArrayList<>();
    private final List<String> scriptNames = new ArrayList<>();
    private ArrayAdapter<String> scriptAdapter;

    private ProcItem selectedProc = null;
    private boolean showInstalledMode = true;
    private volatile boolean hasRoot = false;

    private int dp(int v) {
        return Math.round(v * getResources().getDisplayMetrics().density);
    }

    private GradientDrawable bg(int fill, int stroke, int rad) {
        GradientDrawable gd = new GradientDrawable();
        gd.setColor(fill);
        gd.setCornerRadius(dp(rad));
        if (stroke != 0) gd.setStroke(dp(1), stroke);
        return gd;
    }

    @Override
    protected void onCreate(Bundle savedInstanceState) {
        super.onCreate(savedInstanceState);

        LinearLayout root = new LinearLayout(this);
        root.setOrientation(LinearLayout.VERTICAL);
        root.setBackgroundColor(Color.parseColor("#0D111A"));

        // Main content area above bottom nav
        LinearLayout contentWrap = new LinearLayout(this);
        contentWrap.setOrientation(LinearLayout.VERTICAL);
        contentWrap.setPadding(dp(16), dp(14), dp(16), dp(8));

        final LinearLayout rootModeContainer = new LinearLayout(this);
        rootModeContainer.setOrientation(LinearLayout.VERTICAL);

        final LinearLayout nonRootModeContainer = new LinearLayout(this);
        nonRootModeContainer.setOrientation(LinearLayout.VERTICAL);
        nonRootModeContainer.setVisibility(View.GONE);

        final LinearLayout settingsContainer = new LinearLayout(this);
        settingsContainer.setOrientation(LinearLayout.VERTICAL);
        settingsContainer.setVisibility(View.GONE);

        // ============================================================
        // TAB 1: ROOT MODE (Catalog + Manual)
        // ============================================================
        LinearLayout rootTopBar = new LinearLayout(this);
        rootTopBar.setOrientation(LinearLayout.HORIZONTAL);
        rootTopBar.setGravity(Gravity.CENTER_VERTICAL);
        LinearLayout.LayoutParams rtblp = new LinearLayout.LayoutParams(-1, -2);
        rtblp.bottomMargin = dp(10);

        TextView rootHeaderTv = new TextView(this);
        rootHeaderTv.setText("Root Mode (8)");
        rootHeaderTv.setTextColor(Color.WHITE);
        rootHeaderTv.setTextSize(22);
        rootHeaderTv.setTypeface(Typeface.DEFAULT_BOLD);
        rootTopBar.addView(rootHeaderTv, new LinearLayout.LayoutParams(0, -2, 1f));

        rootStatusText = new TextView(this);
        rootStatusText.setText("Checking...");
        rootStatusText.setTextColor(Color.parseColor("#FBBF24"));
        rootStatusText.setTextSize(11);
        rootStatusText.setTypeface(Typeface.DEFAULT_BOLD);
        rootStatusText.setBackground(bg(0xFF161E2E, 0xFF283548, 16));
        rootStatusText.setPadding(dp(10), dp(5), dp(10), dp(5));
        rootStatusText.setOnClickListener(new View.OnClickListener() {
            @Override public void onClick(View v) {
                checkRootAndBinary();
            }
        });
        rootTopBar.addView(rootStatusText);
        rootModeContainer.addView(rootTopBar, rtblp);

        // Compact Sub-Toggle Row: Katalog | + Manual | Stop
        final ScrollView rootCatalogScroll = new ScrollView(this);
        final LinearLayout manualBox = new LinearLayout(this);
        manualBox.setOrientation(LinearLayout.VERTICAL);
        manualBox.setVisibility(View.GONE);

        LinearLayout rootSubRow = new LinearLayout(this);
        rootSubRow.setOrientation(LinearLayout.HORIZONTAL);
        LinearLayout.LayoutParams rslp = new LinearLayout.LayoutParams(-1, -2);
        rslp.bottomMargin = dp(10);

        final Button subCatBtn = new Button(this);
        subCatBtn.setText("Katalog");
        subCatBtn.setTextColor(Color.parseColor("#0B1324"));
        subCatBtn.setTextSize(12);
        subCatBtn.setTypeface(Typeface.DEFAULT_BOLD);
        subCatBtn.setBackground(bg(0xFFA8C7FA, 0, 18));

        final Button subManualBtn = new Button(this);
        subManualBtn.setText("+ Manual (.so/.js)");
        subManualBtn.setTextColor(Color.parseColor("#94A3B8"));
        subManualBtn.setTextSize(12);
        subManualBtn.setTypeface(Typeface.DEFAULT_BOLD);
        subManualBtn.setBackground(bg(0xFF161E2E, 0xFF283548, 18));

        Button rootCatStopBtn = new Button(this);
        rootCatStopBtn.setText("STOP");
        rootCatStopBtn.setTextColor(Color.parseColor("#FCA5A5"));
        rootCatStopBtn.setTextSize(11);
        rootCatStopBtn.setTypeface(Typeface.DEFAULT_BOLD);
        rootCatStopBtn.setBackground(bg(0xFF2A141A, 0xFF7F1D1D, 18));
        rootCatStopBtn.setOnClickListener(new View.OnClickListener() {
            @Override public void onClick(View v) {
                stopService(new Intent(MainActivity.this, OverlayService.class));
                Toast.makeText(MainActivity.this, "Overlay dihentikan", Toast.LENGTH_SHORT).show();
            }
        });

        subCatBtn.setOnClickListener(new View.OnClickListener() {
            @Override public void onClick(View v) {
                rootCatalogScroll.setVisibility(View.VISIBLE);
                manualBox.setVisibility(View.GONE);
                subCatBtn.setBackground(bg(0xFFA8C7FA, 0, 18));
                subCatBtn.setTextColor(Color.parseColor("#0B1324"));
                subManualBtn.setBackground(bg(0xFF161E2E, 0xFF283548, 18));
                subManualBtn.setTextColor(Color.parseColor("#94A3B8"));
            }
        });
        subManualBtn.setOnClickListener(new View.OnClickListener() {
            @Override public void onClick(View v) {
                rootCatalogScroll.setVisibility(View.GONE);
                manualBox.setVisibility(View.VISIBLE);
                subManualBtn.setBackground(bg(0xFFA8C7FA, 0, 18));
                subManualBtn.setTextColor(Color.parseColor("#0B1324"));
                subCatBtn.setBackground(bg(0xFF161E2E, 0xFF283548, 18));
                subCatBtn.setTextColor(Color.parseColor("#94A3B8"));
            }
        });

        LinearLayout.LayoutParams sbl1 = new LinearLayout.LayoutParams(0, dp(34), 1f);
        sbl1.rightMargin = dp(6);
        LinearLayout.LayoutParams sbl2 = new LinearLayout.LayoutParams(0, dp(34), 1.2f);
        sbl2.rightMargin = dp(6);
        rootSubRow.addView(subCatBtn, sbl1);
        rootSubRow.addView(subManualBtn, sbl2);
        rootSubRow.addView(rootCatStopBtn, new LinearLayout.LayoutParams(dp(64), dp(34)));
        rootModeContainer.addView(rootSubRow, rslp);

        LinearLayout rootCatList = new LinearLayout(this);
        rootCatList.setOrientation(LinearLayout.VERTICAL);
        rootCatalogScroll.addView(rootCatList);

        addCatalogCard(rootCatList, "Survival RPG: Island Escape", "com.action.survival.craft.rpg",
                "asset://libmod_survivalrpg_ext.so", false, "ROOT", "Mod v1.4",
                "ESP, MultiDmg, Fast Attack, Range, Crit Boost, Unli Durable");
        addCatalogCard(rootCatList, "Rumble Stars / CR Game", "com.moco.crgame",
                "asset://libmod_crgame_ext.so", false, "ROOT", "Mod v1.2",
                "Auto Shoot Goal, Unli Stamina, Unli Sprint, Anti Report");
        addCatalogCard(rootCatList, "Arena of Valor (ID)", "com.garena.game.kgid",
                "asset://libmod_aov_ext.so", false, "ROOT", "Mod v1.1",
                "ESP Hero, Map Avatar, FOV Zoom");
        addCatalogCard(rootCatList, "Honor of Kings (Global)", "com.levelinfinite.sgameGlobal",
                "asset://libmod_hok_ext.so", false, "ROOT", "Mod v1.0",
                "Maphack");
        addCatalogCard(rootCatList, "Last Island of Survival", "com.hero.lastday.survive.and",
                "asset://libmod_lastisle_ext.so", false, "ROOT", "Mod v1.0",
                "ESP, Aim Assist, No Recoil, Fast Gather");
        addCatalogCard(rootCatList, "Polygun Arena", "com.polygun.arena",
                "asset://libmod_polygun_ext.so", false, "ROOT", "Mod v1.0",
                "ESP, Aim Assist, Auto HS, Unli Ammo");
        addCatalogCard(rootCatList, "Sausage Man", "com.sofunny.Sausage",
                "asset://libmod_sausage_ext.so", false, "ROOT", "Mod v1.0",
                "ESP, Aim Assist, No Recoil");
        addCatalogCard(rootCatList, "LuvPlace", "com.katkit.luvplace",
                "asset://libmod_luvplace_ext.so", false, "ROOT", "Mod v1.0",
                "Auto Fill Notes, Always Perfect, Fever, Skip Ads");

        rootModeContainer.addView(rootCatalogScroll, new LinearLayout.LayoutParams(-1, 0, 1f));

        // Search Bar with Magnifying Glass (🔍) Button (inside Manual)
        LinearLayout searchRow = new LinearLayout(this);
        searchRow.setOrientation(LinearLayout.HORIZONTAL);
        searchRow.setGravity(Gravity.CENTER_VERTICAL);
        LinearLayout.LayoutParams slp = new LinearLayout.LayoutParams(-1, -2);
        slp.topMargin = dp(4);

        searchInput = new EditText(this);
        searchInput.setHint("Cari com.* (contoh: westland / niantic)...");
        searchInput.setHintTextColor(Color.parseColor("#64748B"));
        searchInput.setTextColor(Color.WHITE);
        searchInput.setTextSize(14);
        searchInput.setSingleLine(true);
        searchInput.setBackground(bg(0xFF161E2E, 0xFF283548, 10));
        searchInput.setPadding(dp(12), dp(10), dp(12), dp(10));

        Button searchIconBtn = new Button(this);
        searchIconBtn.setText("\uD83D\uDD0D");
        searchIconBtn.setTextSize(16);
        searchIconBtn.setTextColor(Color.parseColor("#0B1324"));
        searchIconBtn.setBackground(bg(0xFFA8C7FA, 0, 10));
        searchIconBtn.setOnClickListener(new View.OnClickListener() {
            @Override
            public void onClick(View v) {
                loadProcesses();
            }
        });

        LinearLayout.LayoutParams silp = new LinearLayout.LayoutParams(0, -2, 1f);
        silp.rightMargin = dp(8);
        searchRow.addView(searchInput, silp);
        searchRow.addView(searchIconBtn, new LinearLayout.LayoutParams(dp(48), dp(44)));
        manualBox.addView(searchRow, slp);

        // Mode Toggle + Refresh
        LinearLayout modeRow = new LinearLayout(this);
        modeRow.setOrientation(LinearLayout.HORIZONTAL);
        modeRow.setPadding(0, dp(8), 0, dp(8));

        final Button modeBtn = new Button(this);
        modeBtn.setText("List: Installed (Auto-Launch)");
        modeBtn.setTextColor(Color.WHITE);
        modeBtn.setTextSize(12);
        modeBtn.setBackground(bg(0xFF161E2E, 0xFF283548, 8));
        modeBtn.setOnClickListener(new View.OnClickListener() {
            @Override
            public void onClick(View v) {
                showInstalledMode = !showInstalledMode;
                modeBtn.setText(showInstalledMode ? "List: Installed (Auto-Launch)" : "List: Running (PID)");
                loadProcesses();
            }
        });

        Button refreshBtn = new Button(this);
        refreshBtn.setText("Refresh List");
        refreshBtn.setTextColor(Color.parseColor("#0B1324"));
        refreshBtn.setTextSize(12);
        refreshBtn.setTypeface(Typeface.DEFAULT_BOLD);
        refreshBtn.setBackground(bg(0xFFA8C7FA, 0, 8));
        refreshBtn.setOnClickListener(new View.OnClickListener() {
            @Override
            public void onClick(View v) {
                loadProcesses();
                loadScripts();
            }
        });

        LinearLayout.LayoutParams ml1 = new LinearLayout.LayoutParams(0, dp(38), 1.4f);
        ml1.rightMargin = dp(8);
        modeRow.addView(modeBtn, ml1);
        modeRow.addView(refreshBtn, new LinearLayout.LayoutParams(0, dp(38), 1f));
        manualBox.addView(modeRow);

        procListView = new ListView(this);
        procListView.setBackground(bg(0xFF0A0F18, 0xFF1E293B, 10));
        procAdapter = new ArrayAdapter<ProcItem>(this, android.R.layout.simple_list_item_1, filteredProcs) {
            @Override
            public View getView(int position, View convertView, ViewGroup parent) {
                TextView tv = (TextView) super.getView(position, convertView, parent);
                ProcItem item = getItem(position);
                boolean isSelected = selectedProc != null && item != null
                        && selectedProc.pkg.equals(item.pkg) && selectedProc.pid == item.pid;
                tv.setTextColor(isSelected ? Color.parseColor("#A8C7FA") : Color.WHITE);
                tv.setBackgroundColor(isSelected ? Color.parseColor("#162338") : Color.TRANSPARENT);
                tv.setTextSize(13);
                tv.setPadding(dp(12), dp(10), dp(12), dp(10));
                return tv;
            }
        };
        procListView.setAdapter(procAdapter);
        manualBox.addView(procListView, new LinearLayout.LayoutParams(-1, 0, 1f));

        selectedText = new TextView(this);
        selectedText.setText("Target: (tap salah satu proses di list)");
        selectedText.setTextColor(Color.parseColor("#94A3B8"));
        selectedText.setTextSize(12);
        selectedText.setPadding(0, dp(8), 0, dp(4));
        manualBox.addView(selectedText);

        TextView jsLabel = new TextView(this);
        jsLabel.setText("Pilih Modul Manual (.so / .js) - tanpa preset fitur:");
        jsLabel.setTextColor(Color.parseColor("#CBD5E1"));
        jsLabel.setTextSize(12);
        manualBox.addView(jsLabel);

        LinearLayout jsRow = new LinearLayout(this);
        jsRow.setOrientation(LinearLayout.HORIZONTAL);
        jsRow.setGravity(Gravity.CENTER_VERTICAL);
        LinearLayout.LayoutParams jrlp = new LinearLayout.LayoutParams(-1, -2);
        jrlp.topMargin = dp(4);
        jrlp.bottomMargin = dp(10);

        scriptSpinner = new Spinner(this);
        scriptSpinner.setBackground(bg(0xFF161E2E, 0xFF283548, 8));
        scriptAdapter = new ArrayAdapter<>(this, android.R.layout.simple_spinner_dropdown_item, scriptNames);
        scriptSpinner.setAdapter(scriptAdapter);

        Button browseBtn = new Button(this);
        browseBtn.setText("Browse");
        browseBtn.setTextColor(Color.parseColor("#0B1324"));
        browseBtn.setTextSize(12);
        browseBtn.setTypeface(Typeface.DEFAULT_BOLD);
        browseBtn.setBackground(bg(0xFFA8C7FA, 0, 8));
        browseBtn.setOnClickListener(new View.OnClickListener() {
            @Override
            public void onClick(View v) {
                openJsFilePicker();
            }
        });

        LinearLayout.LayoutParams splp = new LinearLayout.LayoutParams(0, dp(44), 1f);
        splp.rightMargin = dp(8);
        jsRow.addView(scriptSpinner, splp);
        jsRow.addView(browseBtn, new LinearLayout.LayoutParams(dp(84), dp(44)));
        manualBox.addView(jsRow, jrlp);

        LinearLayout actionRow = new LinearLayout(this);
        actionRow.setOrientation(LinearLayout.HORIZONTAL);

        Button injectBtn = new Button(this);
        injectBtn.setText("INJECT & OVERLAY");
        injectBtn.setTextColor(Color.parseColor("#0B1324"));
        injectBtn.setTypeface(Typeface.DEFAULT_BOLD);
        injectBtn.setBackground(bg(0xFFA8C7FA, 0, 22));
        injectBtn.setOnClickListener(new View.OnClickListener() {
            @Override
            public void onClick(View v) {
                startInjectOverlay();
            }
        });

        Button stopBtn = new Button(this);
        stopBtn.setText("STOP");
        stopBtn.setTextColor(Color.parseColor("#FCA5A5"));
        stopBtn.setTypeface(Typeface.DEFAULT_BOLD);
        stopBtn.setBackground(bg(0xFF2A141A, 0xFF7F1D1D, 22));
        stopBtn.setOnClickListener(new View.OnClickListener() {
            @Override
            public void onClick(View v) {
                stopService(new Intent(MainActivity.this, OverlayService.class));
                Toast.makeText(MainActivity.this, "MaximGimang Injektor dihentikan", Toast.LENGTH_SHORT).show();
            }
        });

        LinearLayout.LayoutParams al1 = new LinearLayout.LayoutParams(0, dp(44), 1.5f);
        al1.rightMargin = dp(8);
        actionRow.addView(injectBtn, al1);
        actionRow.addView(stopBtn, new LinearLayout.LayoutParams(0, dp(44), 0.9f));
        manualBox.addView(actionRow);

        rootModeContainer.addView(manualBox, new LinearLayout.LayoutParams(-1, 0, 1f));
        contentWrap.addView(rootModeContainer, new LinearLayout.LayoutParams(-1, 0, 1f));

        // ============================================================
        // TAB 2: NON-ROOT (Banner Export + Tutorial + Game List)
        // ============================================================
        LinearLayout nrTopBar = new LinearLayout(this);
        nrTopBar.setOrientation(LinearLayout.HORIZONTAL);
        nrTopBar.setGravity(Gravity.CENTER_VERTICAL);
        LinearLayout.LayoutParams ntblp = new LinearLayout.LayoutParams(-1, -2);
        ntblp.bottomMargin = dp(10);

        TextView nrHeaderTv = new TextView(this);
        nrHeaderTv.setText("Non-Root (2)");
        nrHeaderTv.setTextColor(Color.WHITE);
        nrHeaderTv.setTextSize(22);
        nrHeaderTv.setTypeface(Typeface.DEFAULT_BOLD);
        nrTopBar.addView(nrHeaderTv, new LinearLayout.LayoutParams(0, -2, 1f));

        Button stopNrBtn = new Button(this);
        stopNrBtn.setText("STOP");
        stopNrBtn.setTextColor(Color.parseColor("#FCA5A5"));
        stopNrBtn.setTextSize(11);
        stopNrBtn.setTypeface(Typeface.DEFAULT_BOLD);
        stopNrBtn.setBackground(bg(0xFF2A141A, 0xFF7F1D1D, 18));
        stopNrBtn.setOnClickListener(new View.OnClickListener() {
            @Override public void onClick(View v) {
                stopService(new Intent(MainActivity.this, OverlayService.class));
                Toast.makeText(MainActivity.this, "Overlay dihentikan", Toast.LENGTH_SHORT).show();
            }
        });
        nrTopBar.addView(stopNrBtn, new LinearLayout.LayoutParams(dp(64), dp(34)));
        nonRootModeContainer.addView(nrTopBar, ntblp);

        ScrollView nonRootScroll = new ScrollView(this);
        LinearLayout nonRootList = new LinearLayout(this);
        nonRootList.setOrientation(LinearLayout.VERTICAL);
        nonRootScroll.addView(nonRootList);

        // Highlighted Banner Card (like Manage Google Services in screenshot)
        LinearLayout exportBanner = new LinearLayout(this);
        exportBanner.setOrientation(LinearLayout.HORIZONTAL);
        exportBanner.setGravity(Gravity.CENTER_VERTICAL);
        exportBanner.setBackground(bg(0xFF132645, 0xFF233E6B, 14));
        exportBanner.setPadding(dp(14), dp(12), dp(14), dp(12));
        exportBanner.setOnClickListener(new View.OnClickListener() {
            @Override public void onClick(View v) {
                exportLibToolToDownload();
            }
        });
        TextView expIcon = new TextView(this);
        expIcon.setText("\u2B07");
        expIcon.setTextColor(Color.parseColor("#60A5FA"));
        expIcon.setTextSize(20);
        expIcon.setPadding(0, 0, dp(12), 0);
        exportBanner.addView(expIcon);

        LinearLayout expTextCol = new LinearLayout(this);
        expTextCol.setOrientation(LinearLayout.VERTICAL);
        TextView expTitle = new TextView(this);
        expTitle.setText("Export libTool.so ke Download");
        expTitle.setTextColor(Color.WHITE);
        expTitle.setTextSize(14);
        expTitle.setTypeface(Typeface.DEFAULT_BOLD);
        TextView expSub = new TextView(this);
        expSub.setText("Tap di sini untuk simpan Download/libTool.so ke Loader");
        expSub.setTextColor(Color.parseColor("#94A3B8"));
        expSub.setTextSize(11);
        expTextCol.addView(expTitle);
        expTextCol.addView(expSub);
        exportBanner.addView(expTextCol, new LinearLayout.LayoutParams(0, -2, 1f));
        LinearLayout.LayoutParams eblp = new LinearLayout.LayoutParams(-1, -2);
        eblp.bottomMargin = dp(10);
        nonRootList.addView(exportBanner, eblp);

        TextView nrGuide = new TextView(this);
        nrGuide.setText("Tutorial Pasang libTool.so ke MultiSpace / Loader Lain:\n"
                + "1. Tap banner di atas untuk export Download/libTool.so\n"
                + "2. Buka APK Loader (Parallel Hub / MultiSpace) pakai MT Manager\n"
                + "3. Masukkan ke folder lib/arm64-v8a/libTool.so lalu sign & install\n"
                + "4. Tap LAUNCH di bawah, lalu buka gamenya di dalam Loader");
        nrGuide.setTextColor(Color.parseColor("#CBD5E1"));
        nrGuide.setTextSize(11);
        nrGuide.setBackground(bg(0xFF141B29, 0xFF1F2937, 12));
        nrGuide.setPadding(dp(12), dp(10), dp(12), dp(10));
        LinearLayout.LayoutParams nclp = new LinearLayout.LayoutParams(-1, -2);
        nclp.bottomMargin = dp(12);
        nonRootList.addView(nrGuide, nclp);

        addCatalogCard(nonRootList, "Survival RPG: Island Escape", "com.action.survival.craft.rpg",
                "asset://libTool.so", true, "NON-ROOT", "Bridge v1.4",
                "ESP, MultiDmg, Fast Attack, Range, Crit Boost, Unli Durable");
        addCatalogCard(nonRootList, "Rumble Stars / CR Game", "com.moco.crgame",
                "asset://libTool.so", true, "NON-ROOT", "Bridge v1.2",
                "Auto Shoot Goal, Unli Stamina, Unli Sprint");

        nonRootModeContainer.addView(nonRootScroll, new LinearLayout.LayoutParams(-1, 0, 1f));
        contentWrap.addView(nonRootModeContainer, new LinearLayout.LayoutParams(-1, 0, 1f));

        // ============================================================
        // TAB 3: PENGATURAN (Screenshot 1 Style)
        // ============================================================
        ScrollView setScroll = new ScrollView(this);
        LinearLayout setBox = new LinearLayout(this);
        setBox.setOrientation(LinearLayout.VERTICAL);
        setScroll.addView(setBox);

        final SharedPreferences prefs = getSharedPreferences("maxim_prefs", MODE_PRIVATE);
        final String hwid = getDeviceHwid();
        String savedUser = prefs.getString("auth_user", "");

        // Gradient Profile Card
        LinearLayout profileCard = new LinearLayout(this);
        profileCard.setOrientation(LinearLayout.VERTICAL);
        GradientDrawable profGrad = new GradientDrawable(
                GradientDrawable.Orientation.TL_BR,
                new int[]{0xFF0F3A5F, 0xFF0F2035});
        profGrad.setCornerRadius(dp(18));
        profileCard.setBackground(profGrad);
        profileCard.setPadding(dp(16), dp(16), dp(16), dp(14));

        LinearLayout profTop = new LinearLayout(this);
        profTop.setOrientation(LinearLayout.HORIZONTAL);
        profTop.setGravity(Gravity.CENTER_VERTICAL);

        final TextView avatarTv = new TextView(this);
        avatarTv.setText(savedUser.isEmpty() ? "M" : savedUser.substring(0, 1).toUpperCase());
        avatarTv.setTextColor(Color.WHITE);
        avatarTv.setTextSize(22);
        avatarTv.setTypeface(Typeface.DEFAULT_BOLD);
        avatarTv.setGravity(Gravity.CENTER);
        avatarTv.setBackground(bg(0xFF4B5563, 0, 28));
        LinearLayout.LayoutParams avlp = new LinearLayout.LayoutParams(dp(56), dp(56));
        avlp.rightMargin = dp(14);
        profTop.addView(avatarTv, avlp);

        LinearLayout profInfo = new LinearLayout(this);
        profInfo.setOrientation(LinearLayout.VERTICAL);
        final TextView profNameTv = new TextView(this);
        profNameTv.setText(savedUser.isEmpty() ? "Guest User" : savedUser);
        profNameTv.setTextColor(Color.WHITE);
        profNameTv.setTextSize(18);
        profNameTv.setTypeface(Typeface.DEFAULT_BOLD);

        final TextView profSubTv = new TextView(this);
        profSubTv.setText(savedUser.isEmpty() ? "Belum login • Tap tombol di bawah" : "Akun Terhubung • Google Sheet");
        profSubTv.setTextColor(Color.parseColor("#CBD5E1"));
        profSubTv.setTextSize(12);

        final TextView planBadgeTv = new TextView(this);
        planBadgeTv.setText(savedUser.isEmpty() ? "FREE" : "ACTIVE");
        planBadgeTv.setTextColor(Color.parseColor("#E2E8F0"));
        planBadgeTv.setTextSize(10);
        planBadgeTv.setTypeface(Typeface.DEFAULT_BOLD);
        planBadgeTv.setBackground(bg(0x00000000, 0xFF64748B, 12));
        planBadgeTv.setPadding(dp(10), dp(2), dp(10), dp(2));
        LinearLayout.LayoutParams pblp = new LinearLayout.LayoutParams(-2, -2);
        pblp.topMargin = dp(5);

        profInfo.addView(profNameTv);
        profInfo.addView(profSubTv);
        profInfo.addView(planBadgeTv, pblp);
        profTop.addView(profInfo, new LinearLayout.LayoutParams(0, -2, 1f));
        profileCard.addView(profTop);

        TextView hwidTapTv = new TextView(this);
        hwidTapTv.setText("HWID: " + hwid + "  (Tap to copy)");
        hwidTapTv.setTextColor(Color.parseColor("#93C5FD"));
        hwidTapTv.setTextSize(11);
        hwidTapTv.setPadding(0, dp(12), 0, dp(12));
        hwidTapTv.setOnClickListener(new View.OnClickListener() {
            @Override public void onClick(View v) {
                copyTextToClipboard("HWID", hwid);
            }
        });
        profileCard.addView(hwidTapTv);

        final Button signOutBtn = new Button(this);
        final Button authActionBtn = new Button(this);
        authActionBtn.setText(savedUser.isEmpty() ? "Login / Register Akun" : "Ganti Akun / Upgrade VIP");
        authActionBtn.setTextColor(Color.parseColor("#0B1324"));
        authActionBtn.setTextSize(13);
        authActionBtn.setTypeface(Typeface.DEFAULT_BOLD);
        authActionBtn.setBackground(bg(0xFFA8C7FA, 0, 22));
        authActionBtn.setOnClickListener(new View.OnClickListener() {
            @Override public void onClick(View v) {
                showAuthDialog(hwid, avatarTv, profNameTv, profSubTv, planBadgeTv, authActionBtn, signOutBtn);
            }
        });
        profileCard.addView(authActionBtn, new LinearLayout.LayoutParams(-1, dp(42)));

        signOutBtn.setText("Sign out");
        signOutBtn.setTextColor(Color.parseColor("#E2E8F0"));
        signOutBtn.setTextSize(12);
        signOutBtn.setBackgroundColor(Color.TRANSPARENT);
        signOutBtn.setVisibility(savedUser.isEmpty() ? View.GONE : View.VISIBLE);
        signOutBtn.setOnClickListener(new View.OnClickListener() {
            @Override public void onClick(View v) {
                prefs.edit().remove("auth_user").apply();
                avatarTv.setText("M");
                profNameTv.setText("Guest User");
                profSubTv.setText("Belum login • Tap tombol di bawah");
                planBadgeTv.setText("FREE");
                authActionBtn.setText("Login / Register Akun");
                signOutBtn.setVisibility(View.GONE);
                Toast.makeText(MainActivity.this, "Berhasil Sign out", Toast.LENGTH_SHORT).show();
            }
        });
        profileCard.addView(signOutBtn, new LinearLayout.LayoutParams(-1, dp(36)));

        LinearLayout.LayoutParams pclp = new LinearLayout.LayoutParams(-1, -2);
        pclp.bottomMargin = dp(12);
        setBox.addView(profileCard, pclp);

        // Secondary Highlight Banner (like Manage Google Services)
        LinearLayout serverBanner = new LinearLayout(this);
        serverBanner.setOrientation(LinearLayout.HORIZONTAL);
        serverBanner.setGravity(Gravity.CENTER_VERTICAL);
        serverBanner.setBackground(bg(0xFF132645, 0xFF233E6B, 14));
        serverBanner.setPadding(dp(14), dp(12), dp(14), dp(12));
        TextView srvIcon = new TextView(this);
        srvIcon.setText("\uD83D\uDC64");
        srvIcon.setTextColor(Color.parseColor("#60A5FA"));
        srvIcon.setTextSize(18);
        srvIcon.setPadding(0, 0, dp(12), 0);
        serverBanner.addView(srvIcon);

        LinearLayout srvCol = new LinearLayout(this);
        srvCol.setOrientation(LinearLayout.VERTICAL);
        TextView srvTitle = new TextView(this);
        srvTitle.setText("Server Auth Google Sheet");
        srvTitle.setTextColor(Color.WHITE);
        srvTitle.setTextSize(14);
        srvTitle.setTypeface(Typeface.DEFAULT_BOLD);
        TextView srvSub = new TextView(this);
        boolean isDummy = DEFAULT_SHEET_URL.contains("DUMMY_DEPLOYMENT_ID");
        srvSub.setText(isDummy
                ? "Mode Dummy aktif — link Web App .gs akan di-include di build berikutnya"
                : "Server Google Spreadsheet aktif & terhubung");
        srvSub.setTextColor(Color.parseColor("#94A3B8"));
        srvSub.setTextSize(11);
        srvCol.addView(srvTitle);
        srvCol.addView(srvSub);
        serverBanner.addView(srvCol, new LinearLayout.LayoutParams(0, -2, 1f));
        LinearLayout.LayoutParams sblp = new LinearLayout.LayoutParams(-1, -2);
        sblp.bottomMargin = dp(16);
        setBox.addView(serverBanner, sblp);

        // Grouped Settings List
        addSettingsSection(setBox, "SISTEM & IZIN");
        addSettingsRow(setBox, "\uD83D\uDEE1", "Cek Status Root", "Deteksi ulang akses root & kirim notifikasi", new View.OnClickListener() {
            @Override public void onClick(View v) { checkRootAndBinary(); }
        });
        addSettingsRow(setBox, "\uD83D\uDCBB", "Izin Overlay (Floating Menu)", "Wajib aktif agar menu mod tampil di atas game", new View.OnClickListener() {
            @Override public void onClick(View v) { requestOverlayPerm(); }
        });
        addSettingsRow(setBox, "\uD83D\uDCC1", "Izin Storage & Notifikasi", "Akses folder Download untuk .so/.js & status root", new View.OnClickListener() {
            @Override public void onClick(View v) { checkAndRequestAllPerms(); }
        });

        addSettingsSection(setBox, "SERVER & SCRIPT");
        addSettingsRow(setBox, "\uD83D\uDCCB", "Salin Script Google Sheet (Code.gs)", "Copy template Apps Script untuk database user + HWID", new View.OnClickListener() {
            @Override public void onClick(View v) { copyTextToClipboard("AppsScript", APPS_SCRIPT_TEMPLATE); }
        });
        addSettingsRow(setBox, "\uD83D\uDD11", "Salin HWID Perangkat", hwid, new View.OnClickListener() {
            @Override public void onClick(View v) { copyTextToClipboard("HWID", hwid); }
        });

        addSettingsSection(setBox, "TENTANG");
        addSettingsRow(setBox, "\u2139", "MaximGimang Injektor", "Root & Non-Root Bridge • HWID Bound", null);

        settingsContainer.addView(setScroll, new LinearLayout.LayoutParams(-1, 0, 1f));
        contentWrap.addView(settingsContainer, new LinearLayout.LayoutParams(-1, 0, 1f));
        root.addView(contentWrap, new LinearLayout.LayoutParams(-1, 0, 1f));

        // ============================================================
        // BOTTOM NAVIGATION BAR (3 Tabs)
        // ============================================================
        View navDivider = new View(this);
        navDivider.setBackgroundColor(Color.parseColor("#1E293B"));
        root.addView(navDivider, new LinearLayout.LayoutParams(-1, dp(1)));

        LinearLayout bottomNav = new LinearLayout(this);
        bottomNav.setOrientation(LinearLayout.HORIZONTAL);
        bottomNav.setBackgroundColor(Color.parseColor("#151C28"));
        bottomNav.setPadding(dp(8), dp(6), dp(8), dp(6));

        final TextView navRoot = new TextView(this);
        navRoot.setText("\uD83D\uDEE1\nRoot Mode");
        navRoot.setGravity(Gravity.CENTER);
        navRoot.setTextColor(Color.parseColor("#A8C7FA"));
        navRoot.setTextSize(11);
        navRoot.setTypeface(Typeface.DEFAULT_BOLD);

        final TextView navNonRoot = new TextView(this);
        navNonRoot.setText("\uD83C\uDFAE\nNon-Root");
        navNonRoot.setGravity(Gravity.CENTER);
        navNonRoot.setTextColor(Color.parseColor("#8E98A8"));
        navNonRoot.setTextSize(11);

        final TextView navSettings = new TextView(this);
        navSettings.setText("\u2699\nPengaturan");
        navSettings.setGravity(Gravity.CENTER);
        navSettings.setTextColor(Color.parseColor("#8E98A8"));
        navSettings.setTextSize(11);

        navRoot.setOnClickListener(new View.OnClickListener() {
            @Override public void onClick(View v) {
                rootModeContainer.setVisibility(View.VISIBLE);
                nonRootModeContainer.setVisibility(View.GONE);
                settingsContainer.setVisibility(View.GONE);
                navRoot.setTextColor(Color.parseColor("#A8C7FA"));
                navRoot.setTypeface(Typeface.DEFAULT_BOLD);
                navNonRoot.setTextColor(Color.parseColor("#8E98A8"));
                navNonRoot.setTypeface(Typeface.DEFAULT);
                navSettings.setTextColor(Color.parseColor("#8E98A8"));
                navSettings.setTypeface(Typeface.DEFAULT);
            }
        });
        navNonRoot.setOnClickListener(new View.OnClickListener() {
            @Override public void onClick(View v) {
                rootModeContainer.setVisibility(View.GONE);
                nonRootModeContainer.setVisibility(View.VISIBLE);
                settingsContainer.setVisibility(View.GONE);
                navNonRoot.setTextColor(Color.parseColor("#A8C7FA"));
                navNonRoot.setTypeface(Typeface.DEFAULT_BOLD);
                navRoot.setTextColor(Color.parseColor("#8E98A8"));
                navRoot.setTypeface(Typeface.DEFAULT);
                navSettings.setTextColor(Color.parseColor("#8E98A8"));
                navSettings.setTypeface(Typeface.DEFAULT);
            }
        });
        navSettings.setOnClickListener(new View.OnClickListener() {
            @Override public void onClick(View v) {
                rootModeContainer.setVisibility(View.GONE);
                nonRootModeContainer.setVisibility(View.GONE);
                settingsContainer.setVisibility(View.VISIBLE);
                navSettings.setTextColor(Color.parseColor("#A8C7FA"));
                navSettings.setTypeface(Typeface.DEFAULT_BOLD);
                navRoot.setTextColor(Color.parseColor("#8E98A8"));
                navRoot.setTypeface(Typeface.DEFAULT);
                navNonRoot.setTextColor(Color.parseColor("#8E98A8"));
                navNonRoot.setTypeface(Typeface.DEFAULT);
            }
        });

        bottomNav.addView(navRoot, new LinearLayout.LayoutParams(0, dp(46), 1f));
        bottomNav.addView(navNonRoot, new LinearLayout.LayoutParams(0, dp(46), 1f));
        bottomNav.addView(navSettings, new LinearLayout.LayoutParams(0, dp(46), 1f));
        root.addView(bottomNav, new LinearLayout.LayoutParams(-1, -2));

        setContentView(root);

        searchInput.addTextChangedListener(new TextWatcher() {
            @Override public void beforeTextChanged(CharSequence s, int start, int count, int after) {}
            @Override public void onTextChanged(CharSequence s, int start, int before, int count) { filterProcs(); }
            @Override public void afterTextChanged(Editable s) {}
        });

        procListView.setOnItemClickListener(new AdapterView.OnItemClickListener() {
            @Override
            public void onItemClick(AdapterView<?> parent, View view, int position, long id) {
                selectedProc = filteredProcs.get(position);
                selectedText.setText("Target: " + selectedProc.toString());
                procAdapter.notifyDataSetChanged();
            }
        });

        checkRootAndBinary(false);
        loadScripts();
        requestNotifPermIfNeeded();
    }

    private void requestNotifPermIfNeeded() {
        if (Build.VERSION.SDK_INT >= 33) {
            if (checkSelfPermission("android.permission.POST_NOTIFICATIONS") != PackageManager.PERMISSION_GRANTED) {
                requestPermissions(new String[]{"android.permission.POST_NOTIFICATIONS"}, 101);
            }
        }
    }

    private void checkAndRequestAllPerms() {
        boolean hasInternet = checkSelfPermission(Manifest.permission.INTERNET) == PackageManager.PERMISSION_GRANTED;
        boolean hasOverlay = Build.VERSION.SDK_INT < Build.VERSION_CODES.M || Settings.canDrawOverlays(this);
        boolean hasStorage = Build.VERSION.SDK_INT >= Build.VERSION_CODES.R
                ? Environment.isExternalStorageManager()
                : (Build.VERSION.SDK_INT < Build.VERSION_CODES.M
                    || checkSelfPermission(Manifest.permission.READ_EXTERNAL_STORAGE) == PackageManager.PERMISSION_GRANTED);
        boolean hasNotif = Build.VERSION.SDK_INT < 33
                || checkSelfPermission("android.permission.POST_NOTIFICATIONS") == PackageManager.PERMISSION_GRANTED;

        if (!hasOverlay) {
            requestOverlayPerm();
            return;
        }
        if (!hasStorage) {
            requestStoragePerm();
            return;
        }
        if (!hasNotif) {
            requestNotifPermIfNeeded();
            return;
        }
        Toast.makeText(this,
                "Internet: " + (hasInternet ? "OK" : "TIDAK ADA (Reinstall APK!)")
                        + " | Overlay: OK | Storage: OK | Notif: OK",
                Toast.LENGTH_LONG).show();
    }

    private void resetGuestFreeFire() {
        if (!hasRoot) {
            Toast.makeText(this, "Butuh akses Root untuk reset akun Guest!", Toast.LENGTH_SHORT).show();
            return;
        }
        Toast.makeText(this, "Mereset akun Guest FF...", Toast.LENGTH_SHORT).show();
        new Thread(new Runnable() {
            @Override
            public void run() {
                boolean ok = false;
                try {
                    String cmd = "am force-stop com.dts.freefiremax; "
                            + "am force-stop com.dts.freefireth; "
                            + "rm -rf /storage/emulated/0/com.garena.msdk; "
                            + "rm -rf /storage/emulated/0/Android/data/com.dts.freefiremax/files/com.garena.msdk*; "
                            + "rm -rf /storage/emulated/0/Android/data/com.dts.freefireth/files/com.garena.msdk*; "
                            + "rm -f /data/data/com.dts.freefiremax/shared_prefs/com.dts.freefiremax.v2.playerprefs.xml; "
                            + "rm -f /data/data/com.dts.freefireth/shared_prefs/com.dts.freefireth.v2.playerprefs.xml; "
                            + "rm -rf /data/data/com.dts.freefiremax/files/com.garena.msdk*; "
                            + "rm -rf /data/data/com.dts.freefireth/files/com.garena.msdk*; "
                            + "echo GUEST_RESET_OK";
                    Process p = Runtime.getRuntime().exec(new String[]{"su", "-c", cmd});
                    BufferedReader br = new BufferedReader(new InputStreamReader(p.getInputStream()));
                    String line;
                    while ((line = br.readLine()) != null) {
                        if (line.contains("GUEST_RESET_OK")) ok = true;
                    }
                    p.waitFor();
                } catch (Exception ignored) {}

                final boolean finalOk = ok;
                runOnUiThread(new Runnable() {
                    @Override
                    public void run() {
                        Toast.makeText(MainActivity.this,
                                finalOk ? "Akun Guest FF / FF Max berhasil di-reset!" : "Gagal reset Guest!",
                                Toast.LENGTH_LONG).show();
                    }
                });
            }
        }).start();
    }

    private void checkRootAndBinary() {
        checkRootAndBinary(false);
    }

    private void checkRootAndBinary(final boolean showNotif) {
        new Thread(new Runnable() {
            @Override
            public void run() {
                boolean rooted = false;
                boolean hasInjectBin = false;
                try {
                    Process p = Runtime.getRuntime().exec(new String[]{
                            "su", "-c", "id; [ -x /data/local/tmp/frida-inject ] && echo BIN_OK"
                    });
                    BufferedReader br = new BufferedReader(new InputStreamReader(p.getInputStream()));
                    String line;
                    while ((line = br.readLine()) != null) {
                        if (line.contains("uid=0")) rooted = true;
                        if (line.contains("BIN_OK")) hasInjectBin = true;
                    }
                    p.waitFor();
                } catch (Exception ignored) {}

                final boolean finalRoot = rooted;
                final boolean finalBin = hasInjectBin;
                hasRoot = finalRoot;

                runOnUiThread(new Runnable() {
                    @Override
                    public void run() {
                        if (!finalRoot) {
                            rootStatusText.setText("NON-ROOT");
                            rootStatusText.setTextColor(Color.parseColor("#EF4444"));
                        } else if (!finalBin) {
                            rootStatusText.setText("ROOT OK");
                            rootStatusText.setTextColor(Color.parseColor("#22C55E"));
                        } else {
                            rootStatusText.setText("ROOT OK");
                            rootStatusText.setTextColor(Color.parseColor("#22C55E"));
                        }
                        loadProcesses();
                        if (showNotif) {
                            sendRootStatusNotification(finalRoot);
                            Toast.makeText(MainActivity.this,
                                    finalRoot ? "Root terdeteksi (uid=0)" : "Root tidak terdeteksi — gunakan mode Non-Root",
                                    Toast.LENGTH_SHORT).show();
                        }
                    }
                });
            }
        }).start();
    }

    private void requestOverlayPerm() {
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.M && !Settings.canDrawOverlays(this)) {
            Intent i = new Intent(Settings.ACTION_MANAGE_OVERLAY_PERMISSION,
                    Uri.parse("package:" + getPackageName()));
            startActivity(i);
        } else {
            Toast.makeText(this, "Izin Overlay sudah aktif", Toast.LENGTH_SHORT).show();
        }
    }

    private void requestStoragePerm() {
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.R) {
            if (!Environment.isExternalStorageManager()) {
                Intent i = new Intent(Settings.ACTION_MANAGE_APP_ALL_FILES_ACCESS_PERMISSION,
                        Uri.parse("package:" + getPackageName()));
                startActivity(i);
                return;
            }
        } else if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.M) {
            if (checkSelfPermission(Manifest.permission.READ_EXTERNAL_STORAGE) != PackageManager.PERMISSION_GRANTED) {
                requestPermissions(new String[]{
                        Manifest.permission.READ_EXTERNAL_STORAGE,
                        Manifest.permission.WRITE_EXTERNAL_STORAGE
                }, 100);
                return;
            }
        }
        Toast.makeText(this, "Izin Storage sudah aktif", Toast.LENGTH_SHORT).show();
        loadScripts();
    }

    private void loadProcesses() {
        new Thread(new Runnable() {
            @Override
            public void run() {
                final Map<String, ProcItem> dedup = new LinkedHashMap<>();
                try {
                    String cmd = showInstalledMode
                            ? "pm list packages -3 | sed 's/package://g' | grep '^com\\.' | sort"
                            : "ps -A -o PID,NAME 2>/dev/null || ps -eo pid,args 2>/dev/null";
                    Process p = Runtime.getRuntime().exec(new String[]{"su", "-c", cmd});
                    BufferedReader br = new BufferedReader(new InputStreamReader(p.getInputStream()));
                    String line;
                    while ((line = br.readLine()) != null) {
                        line = line.trim();
                        if (line.isEmpty()) continue;
                        if (showInstalledMode) {
                            if (line.startsWith("com.")) {
                                dedup.put(line, new ProcItem(0, line));
                            }
                        } else {
                            String[] parts = line.split("\\s+");
                            if (parts.length >= 2) {
                                try {
                                    int pid = Integer.parseInt(parts[0]);
                                    String pkg = parts[parts.length - 1];
                                    if (pkg.startsWith("com.") && !pkg.contains(":")) {
                                        dedup.put(pkg + ":" + pid, new ProcItem(pid, pkg));
                                    }
                                } catch (NumberFormatException ignored) {}
                            }
                        }
                    }
                } catch (Exception ignored) {}

                final List<ProcItem> found = new ArrayList<>(dedup.values());
                runOnUiThread(new Runnable() {
                    @Override
                    public void run() {
                        allProcs.clear();
                        allProcs.addAll(found);
                        if (selectedProc == null) {
                            String lastPkg = getSharedPreferences("maxim_prefs", MODE_PRIVATE).getString("last_pkg", "");
                            if (!lastPkg.isEmpty()) {
                                for (ProcItem it : found) {
                                    if (it.pkg.equals(lastPkg)) {
                                        selectedProc = it;
                                        if (selectedText != null) {
                                            selectedText.setText("Target: " + it.pkg + (it.pid > 0 ? " (PID: " + it.pid + ")" : " (Auto-Launch)"));
                                        }
                                        break;
                                    }
                                }
                            }
                        }
                        filterProcs();
                    }
                });
            }
        }).start();
    }

    private void filterProcs() {
        String q = searchInput.getText().toString().trim().toLowerCase();
        filteredProcs.clear();
        for (ProcItem item : allProcs) {
            if (q.isEmpty() || item.pkg.toLowerCase().contains(q)
                    || String.valueOf(item.pid).contains(q)) {
                filteredProcs.add(item);
            }
        }
        procAdapter.notifyDataSetChanged();
    }

    private void loadScripts() {
        scriptPaths.clear();
        scriptNames.clear();
        try {
            String[] assetFiles = getAssets().list("");
            if (assetFiles != null) {
                for (String name : assetFiles) {
                    if (name.endsWith(".so") || name.endsWith(".js")) {
                        scriptPaths.add("asset://" + name);
                        scriptNames.add("[Built-in] " + name);
                    }
                }
            }
        } catch (Exception ignored) {}
        File[] dirs = new File[]{
                new File("/storage/emulated/0/Documents/frdjs"),
                new File("/storage/emulated/0/Documents"),
                new File("/storage/emulated/0/Download")
        };
        for (File dir : dirs) {
            File[] files = dir.listFiles();
            if (files == null) continue;
            for (File f : files) {
                if (f.isFile() && (f.getName().endsWith(".js") || f.getName().endsWith(".so"))) {
                    scriptPaths.add(f.getAbsolutePath());
                    scriptNames.add(f.getName() + "  (" + dir.getName() + ")");
                }
            }
        }
        if (scriptNames.isEmpty()) {
            scriptNames.add("(Tidak ada file .so / .js di Documents / Download)");
        }
        scriptAdapter.notifyDataSetChanged();
        String lastScript = getSharedPreferences("maxim_prefs", MODE_PRIVATE).getString("last_script", "");
        if (!lastScript.isEmpty()) {
            for (int si = 0; si < scriptPaths.size(); si++) {
                if (scriptPaths.get(si).equals(lastScript)) {
                    scriptSpinner.setSelection(si);
                    break;
                }
            }
        }
    }

    private void addCatalogCard(LinearLayout parent, final String title, final String pkg,
                                final String script, final boolean isNonRoot, String badge,
                                String modVersion, String features) {
        LinearLayout row = new LinearLayout(this);
        row.setOrientation(LinearLayout.HORIZONTAL);
        row.setGravity(Gravity.CENTER_VERTICAL);
        row.setPadding(dp(2), dp(8), dp(2), dp(8));

        // App Icon (48dp x 48dp)
        Drawable appIcon = null;
        try {
            appIcon = getPackageManager().getApplicationIcon(pkg);
        } catch (Exception ignored) {}

        if (appIcon != null) {
            ImageView iv = new ImageView(this);
            iv.setImageDrawable(appIcon);
            iv.setScaleType(ImageView.ScaleType.CENTER_CROP);
            LinearLayout.LayoutParams ilp = new LinearLayout.LayoutParams(dp(48), dp(48));
            ilp.rightMargin = dp(12);
            row.addView(iv, ilp);
        } else {
            TextView iconFallback = new TextView(this);
            iconFallback.setText(title.length() > 0 ? title.substring(0, 1).toUpperCase() : "G");
            iconFallback.setTextColor(Color.parseColor("#A8C7FA"));
            iconFallback.setTextSize(18);
            iconFallback.setTypeface(Typeface.DEFAULT_BOLD);
            iconFallback.setGravity(Gravity.CENTER);
            iconFallback.setBackground(bg(0xFF162238, 0xFF283B5E, 12));
            LinearLayout.LayoutParams ilp = new LinearLayout.LayoutParams(dp(48), dp(48));
            ilp.rightMargin = dp(12);
            row.addView(iconFallback, ilp);
        }

        // Info Column
        LinearLayout infoCol = new LinearLayout(this);
        infoCol.setOrientation(LinearLayout.VERTICAL);

        TextView tvTitle = new TextView(this);
        tvTitle.setText(title);
        tvTitle.setTextColor(Color.WHITE);
        tvTitle.setTextSize(15);
        tvTitle.setTypeface(Typeface.DEFAULT_BOLD);
        infoCol.addView(tvTitle);

        TextView tvPkg = new TextView(this);
        tvPkg.setText("\uD83D\uDCE6 " + pkg);
        tvPkg.setTextColor(Color.parseColor("#94A3B8"));
        tvPkg.setTextSize(11);
        infoCol.addView(tvPkg);

        String gameVer = getInstalledAppVersion(pkg);
        TextView tvVer = new TextView(this);
        tvVer.setText("\uD83D\uDD52 " + gameVer + " • " + modVersion);
        tvVer.setTextColor(Color.parseColor("#94A3B8"));
        tvVer.setTextSize(11);
        infoCol.addView(tvVer);

        TextView tvFeat = new TextView(this);
        tvFeat.setText(features);
        tvFeat.setTextColor(Color.parseColor("#64748B"));
        tvFeat.setTextSize(10);
        infoCol.addView(tvFeat);

        LinearLayout.LayoutParams iclp = new LinearLayout.LayoutParams(0, -2, 1f);
        iclp.rightMargin = dp(10);
        row.addView(infoCol, iclp);

        // Pill LAUNCH button
        Button launchBtn = new Button(this);
        launchBtn.setText("LAUNCH");
        launchBtn.setTextColor(Color.parseColor("#0B1324"));
        launchBtn.setTextSize(11);
        launchBtn.setTypeface(Typeface.DEFAULT_BOLD);
        launchBtn.setBackground(bg(0xFFA8C7FA, 0, 18));
        launchBtn.setPadding(dp(14), 0, dp(14), 0);
        launchBtn.setOnClickListener(new View.OnClickListener() {
            @Override public void onClick(View v) {
                if (isNonRoot) {
                    startNonRootBridgeOverlay(pkg);
                } else {
                    startCatalogRootMod(pkg, script, title);
                }
            }
        });
        row.addView(launchBtn, new LinearLayout.LayoutParams(-2, dp(34)));

        parent.addView(row, new LinearLayout.LayoutParams(-1, -2));
    }

    private void startCatalogRootMod(String pkg, String script, String title) {
        if (!hasRoot) {
            Toast.makeText(this, "Mod ini butuh akses Root! Gunakan tab NON-ROOT untuk Multi Space.", Toast.LENGTH_LONG).show();
            checkRootAndBinary();
            return;
        }
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.M && !Settings.canDrawOverlays(this)) {
            requestOverlayPerm();
            Toast.makeText(this, "Aktifkan izin Display over other apps dulu", Toast.LENGTH_LONG).show();
            return;
        }
        Intent i = new Intent(this, OverlayService.class);
        i.putExtra(OverlayService.EXTRA_PKG, pkg);
        i.putExtra(OverlayService.EXTRA_PID, 0);
        i.putExtra(OverlayService.EXTRA_SCRIPT, script);
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.O) {
            startForegroundService(i);
        } else {
            startService(i);
        }
        Toast.makeText(this, "Menjalankan " + title + "...", Toast.LENGTH_SHORT).show();
    }

    private void exportLibToolToDownload() {
        try {
            File outFile = new File("/storage/emulated/0/Download/libTool.so");
            InputStream is = getAssets().open("libTool.so");
            FileOutputStream fos = new FileOutputStream(outFile);
            byte[] buf = new byte[8192];
            int n;
            while ((n = is.read(buf)) > 0) {
                fos.write(buf, 0, n);
            }
            fos.close();
            is.close();
            Toast.makeText(this, "Exported: " + outFile.getAbsolutePath(), Toast.LENGTH_LONG).show();
        } catch (Exception e) {
            Toast.makeText(this, "Gagal export (cek Izin Storage): " + e.getMessage(), Toast.LENGTH_LONG).show();
        }
    }

    private void startNonRootBridgeOverlay(String pkg) {
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.M && !Settings.canDrawOverlays(this)) {
            requestOverlayPerm();
            Toast.makeText(this, "Aktifkan izin Display over other apps dulu", Toast.LENGTH_LONG).show();
            return;
        }
        Intent i = new Intent(this, OverlayService.class);
        i.putExtra(OverlayService.EXTRA_PKG, pkg);
        i.putExtra(OverlayService.EXTRA_PID, 0);
        i.putExtra(OverlayService.EXTRA_SCRIPT, "asset://libTool.so");
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.O) {
            startForegroundService(i);
        } else {
            startService(i);
        }
        Toast.makeText(this, "Non-Root Bridge aktif! Buka game di Multi Space.", Toast.LENGTH_SHORT).show();
    }

    private void startInjectOverlay() {
        if (!hasRoot) {
            Toast.makeText(this, "Akses Root ditolak / tidak ada! Berikan izin Root dulu.", Toast.LENGTH_LONG).show();
            checkRootAndBinary();
            return;
        }
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.M && !Settings.canDrawOverlays(this)) {
            requestOverlayPerm();
            Toast.makeText(this, "Aktifkan izin Display over other apps dulu", Toast.LENGTH_LONG).show();
            return;
        }
        if (selectedProc == null) {
            Toast.makeText(this, "Pilih proses com.* dari list dulu!", Toast.LENGTH_SHORT).show();
            return;
        }
        int idx = scriptSpinner.getSelectedItemPosition();
        if (idx < 0 || idx >= scriptPaths.size()) {
            Toast.makeText(this, "Tidak ada script .js yang dipilih!", Toast.LENGTH_SHORT).show();
            return;
        }

        String chosenScript = scriptPaths.get(idx);
        getSharedPreferences("maxim_prefs", MODE_PRIVATE).edit()
                .putString("last_pkg", selectedProc.pkg)
                .putString("last_script", chosenScript)
                .apply();

        Intent i = new Intent(this, OverlayService.class);
        i.putExtra(OverlayService.EXTRA_PKG, selectedProc.pkg);
        i.putExtra(OverlayService.EXTRA_PID, selectedProc.pid);
        i.putExtra(OverlayService.EXTRA_SCRIPT, chosenScript);
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.O) {
            startForegroundService(i);
        } else {
            startService(i);
        }
        if (selectedProc.pid > 0) {
            try {
                Intent launch = getPackageManager().getLaunchIntentForPackage(selectedProc.pkg);
                if (launch != null) {
                    launch.addFlags(Intent.FLAG_ACTIVITY_NEW_TASK | Intent.FLAG_ACTIVITY_REORDER_TO_FRONT);
                    startActivity(launch);
                }
            } catch (Exception ignored) {}
        }
        Toast.makeText(this, "MaximGimang Injektor aktif! Membuka game...", Toast.LENGTH_SHORT).show();
    }

    private void openJsFilePicker() {
        Intent intent = new Intent(Intent.ACTION_OPEN_DOCUMENT);
        intent.addCategory(Intent.CATEGORY_OPENABLE);
        intent.setType("*/*");
        startActivityForResult(intent, REQ_BROWSE_JS);
    }

    @Override
    protected void onActivityResult(int requestCode, int resultCode, Intent data) {
        super.onActivityResult(requestCode, resultCode, data);
        if (requestCode == REQ_BROWSE_JS && resultCode == RESULT_OK && data != null && data.getData() != null) {
            String path = resolveOrCopyJsUri(data.getData());
            if (path == null) {
                Toast.makeText(this, "Gagal membaca file JS", Toast.LENGTH_SHORT).show();
                return;
            }
            int existing = scriptPaths.indexOf(path);
            if (existing >= 0) {
                scriptSpinner.setSelection(existing);
            } else {
                if (scriptPaths.isEmpty()) {
                    scriptNames.clear();
                }
                File f = new File(path);
                scriptPaths.add(0, path);
                scriptNames.add(0, f.getName() + "  (Browse)");
                scriptAdapter.notifyDataSetChanged();
        String lastScript = getSharedPreferences("maxim_prefs", MODE_PRIVATE).getString("last_script", "");
        if (!lastScript.isEmpty()) {
            for (int si = 0; si < scriptPaths.size(); si++) {
                if (scriptPaths.get(si).equals(lastScript)) {
                    scriptSpinner.setSelection(si);
                    break;
                }
            }
        }
                scriptSpinner.setSelection(0);
            }
            Toast.makeText(this, "Dipilih: " + new File(path).getName(), Toast.LENGTH_SHORT).show();
        }
    }

    private String resolveOrCopyJsUri(Uri uri) {
        try {
            if ("file".equalsIgnoreCase(uri.getScheme())) {
                return uri.getPath();
            }
            if (DocumentsContract.isDocumentUri(this, uri)) {
                String auth = uri.getAuthority();
                if ("com.android.externalstorage.documents".equals(auth)) {
                    String docId = DocumentsContract.getDocumentId(uri);
                    String[] split = docId.split(":");
                    if (split.length >= 2 && "primary".equalsIgnoreCase(split[0])) {
                        File direct = new File(Environment.getExternalStorageDirectory(), split[1]);
                        if (direct.exists()) return direct.getAbsolutePath();
                    }
                }
            }
            String fileName = "picked_script.js";
            Cursor c = getContentResolver().query(uri, null, null, null, null);
            if (c != null) {
                int idx = c.getColumnIndex(OpenableColumns.DISPLAY_NAME);
                if (c.moveToFirst() && idx >= 0) {
                    fileName = c.getString(idx);
                }
                c.close();
            }
            File outFile = new File(getCacheDir(), fileName);
            InputStream is = getContentResolver().openInputStream(uri);
            if (is == null) return null;
            FileOutputStream fos = new FileOutputStream(outFile, false);
            byte[] buf = new byte[4096];
            int n;
            while ((n = is.read(buf)) > 0) {
                fos.write(buf, 0, n);
            }
            fos.close();
            is.close();
            return outFile.getAbsolutePath();
        } catch (Exception e) {
            return null;
        }
    }

    private static final String APPS_SCRIPT_TEMPLATE =
            "function doPost(e) {\n" +
            "  var sheet = SpreadsheetApp.getActiveSpreadsheet().getSheetByName('Users') || SpreadsheetApp.getActiveSpreadsheet().insertSheet('Users');\n" +
            "  if (sheet.getLastRow() === 0) sheet.appendRow(['Username', 'Password', 'HWID', 'Status', 'CreatedAt']);\n" +
            "  var body = JSON.parse(e.postData.contents || '{}');\n" +
            "  var action = (body.action || '').toLowerCase();\n" +
            "  var user = (body.username || '').trim();\n" +
            "  var pass = (body.password || '').trim();\n" +
            "  var hwid = (body.hwid || '').trim();\n" +
            "  if (!user || !pass) return ContentService.createTextOutput(JSON.stringify({ok:false, msg:'Username/password kosong'})).setMimeType(ContentService.MimeType.JSON);\n" +
            "  var rows = sheet.getDataRange().getValues();\n" +
            "  if (action === 'register') {\n" +
            "    for (var i = 1; i < rows.length; i++) {\n" +
            "      if (String(rows[i][0]) === user) return ContentService.createTextOutput(JSON.stringify({ok:false, msg:'Username sudah terdaftar'})).setMimeType(ContentService.MimeType.JSON);\n" +
            "    }\n" +
            "    sheet.appendRow([user, pass, hwid, 'ACTIVE', new Date().toISOString()]);\n" +
            "    return ContentService.createTextOutput(JSON.stringify({ok:true, msg:'Registrasi berhasil'})).setMimeType(ContentService.MimeType.JSON);\n" +
            "  }\n" +
            "  if (action === 'login') {\n" +
            "    for (var i = 1; i < rows.length; i++) {\n" +
            "      if (String(rows[i][0]) === user && String(rows[i][1]) === pass) {\n" +
            "        if (String(rows[i][3]) !== 'ACTIVE') return ContentService.createTextOutput(JSON.stringify({ok:false, msg:'Akun nonaktif'})).setMimeType(ContentService.MimeType.JSON);\n" +
            "        var savedHwid = String(rows[i][2] || '');\n" +
            "        if (savedHwid && savedHwid !== hwid) return ContentService.createTextOutput(JSON.stringify({ok:false, msg:'HWID tidak cocok'})).setMimeType(ContentService.MimeType.JSON);\n" +
            "        if (!savedHwid) sheet.getRange(i + 1, 3).setValue(hwid);\n" +
            "        return ContentService.createTextOutput(JSON.stringify({ok:true, msg:'Login berhasil'})).setMimeType(ContentService.MimeType.JSON);\n" +
            "      }\n" +
            "    }\n" +
            "    return ContentService.createTextOutput(JSON.stringify({ok:false, msg:'Username atau password salah'})).setMimeType(ContentService.MimeType.JSON);\n" +
            "  }\n" +
            "  return ContentService.createTextOutput(JSON.stringify({ok:false, msg:'Action tidak dikenal'})).setMimeType(ContentService.MimeType.JSON);\n" +
            "}";

    private String getInstalledAppVersion(String pkg) {
        try {
            PackageInfo pi = getPackageManager().getPackageInfo(pkg, 0);
            String verName = pi.versionName != null ? pi.versionName : "?";
            return "v" + verName + " (" + pi.versionCode + ")";
        } catch (Exception e) {
            return "Belum terinstall";
        }
    }

    private void sendRootStatusNotification(boolean rooted) {
        try {
            NotificationManager nm = (NotificationManager) getSystemService(NOTIFICATION_SERVICE);
            if (nm == null) return;
            String chId = "maxim_root_silent";
            if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.O) {
                NotificationChannel ch = new NotificationChannel(
                        chId, "Status Root MaximGimang", NotificationManager.IMPORTANCE_LOW);
                nm.createNotificationChannel(ch);
            }
            Notification.Builder nb = Build.VERSION.SDK_INT >= Build.VERSION_CODES.O
                    ? new Notification.Builder(this, chId)
                    : new Notification.Builder(this);
            nb.setSmallIcon(android.R.drawable.ic_dialog_info)
                    .setContentTitle(rooted ? "Root Terdeteksi (uid=0)" : "Root Tidak Terdeteksi")
                    .setContentText(rooted
                            ? "Mode Root siap digunakan di MaximGimang Injektor."
                            : "Perangkat non-root: gunakan tab NON-ROOT + MultiSpace.")
                    .setAutoCancel(true);
            nm.notify(1002, nb.build());
        } catch (Exception ignored) {}
    }

    private String getDeviceHwid() {
        try {
            String androidId = Settings.Secure.getString(getContentResolver(), Settings.Secure.ANDROID_ID);
            String raw = (androidId != null ? androidId : "unknown") + "|" + Build.BRAND + "|" + Build.MODEL + "|" + Build.BOARD;
            MessageDigest md = MessageDigest.getInstance("SHA-256");
            byte[] digest = md.digest(raw.getBytes(StandardCharsets.UTF_8));
            StringBuilder sb = new StringBuilder();
            for (int i = 0; i < 8; i++) {
                sb.append(String.format("%02X", digest[i]));
            }
            return "MG-" + sb.toString();
        } catch (Exception e) {
            return "MG-UNKNOWN";
        }
    }

    private void copyTextToClipboard(String label, String text) {
        try {
            ClipboardManager cm = (ClipboardManager) getSystemService(CLIPBOARD_SERVICE);
            if (cm != null) {
                cm.setPrimaryClip(ClipData.newPlainText(label, text));
                Toast.makeText(this, label + " disalin ke clipboard", Toast.LENGTH_SHORT).show();
            }
        } catch (Exception e) {
            Toast.makeText(this, "Gagal menyalin: " + e.getMessage(), Toast.LENGTH_SHORT).show();
        }
    }

    private static final String DEFAULT_SHEET_URL = "https://script.google.com/macros/s/AKfycbzILKNcIAdR0_Ol_8pVeKAWHtzTCMaqiHi34vrGcqNGT5PthCL8VcboVWKqjzJbe73ScA/exec";

    private void addSettingsSection(LinearLayout parent, String title) {
        TextView tv = new TextView(this);
        tv.setText(title);
        tv.setTextColor(Color.parseColor("#8E98A8"));
        tv.setTextSize(11);
        tv.setTypeface(Typeface.DEFAULT_BOLD);
        tv.setPadding(dp(4), dp(10), 0, dp(6));
        parent.addView(tv);
    }

    private void addSettingsRow(LinearLayout parent, String icon, String title, String sub, View.OnClickListener listener) {
        LinearLayout row = new LinearLayout(this);
        row.setOrientation(LinearLayout.HORIZONTAL);
        row.setGravity(Gravity.CENTER_VERTICAL);
        row.setPadding(dp(4), dp(10), dp(4), dp(10));
        if (listener != null) row.setOnClickListener(listener);

        TextView iv = new TextView(this);
        iv.setText(icon);
        iv.setTextSize(18);
        iv.setTextColor(Color.parseColor("#94A3B8"));
        iv.setGravity(Gravity.CENTER);
        LinearLayout.LayoutParams ilp = new LinearLayout.LayoutParams(dp(34), dp(34));
        ilp.rightMargin = dp(12);
        row.addView(iv, ilp);

        LinearLayout col = new LinearLayout(this);
        col.setOrientation(LinearLayout.VERTICAL);
        TextView tvT = new TextView(this);
        tvT.setText(title);
        tvT.setTextColor(Color.WHITE);
        tvT.setTextSize(14);
        tvT.setTypeface(Typeface.DEFAULT_BOLD);
        TextView tvS = new TextView(this);
        tvS.setText(sub);
        tvS.setTextColor(Color.parseColor("#8E98A8"));
        tvS.setTextSize(11);
        col.addView(tvT);
        col.addView(tvS);
        row.addView(col, new LinearLayout.LayoutParams(0, -2, 1f));
        parent.addView(row);
    }

    private void showAuthDialog(final String hwid, final TextView avatarTv, final TextView profNameTv,
                                final TextView profSubTv, final TextView planBadgeTv,
                                final Button authActionBtn, final Button signOutBtn) {
        LinearLayout box = new LinearLayout(this);
        box.setOrientation(LinearLayout.VERTICAL);
        box.setBackgroundColor(Color.parseColor("#111827"));
        box.setPadding(dp(18), dp(16), dp(18), dp(12));

        TextView hwidInfo = new TextView(this);
        hwidInfo.setText("HWID: " + hwid);
        hwidInfo.setTextColor(Color.parseColor("#93C5FD"));
        hwidInfo.setTextSize(11);
        hwidInfo.setPadding(0, 0, 0, dp(10));
        box.addView(hwidInfo);

        final EditText userInput = new EditText(this);
        userInput.setHint("Username");
        userInput.setHintTextColor(Color.parseColor("#64748B"));
        userInput.setTextColor(Color.WHITE);
        userInput.setTextSize(14);
        userInput.setSingleLine(true);
        userInput.setBackground(bg(0xFF1E293B, 0xFF334155, 10));
        userInput.setPadding(dp(12), dp(10), dp(12), dp(10));
        LinearLayout.LayoutParams ulp = new LinearLayout.LayoutParams(-1, -2);
        ulp.bottomMargin = dp(10);
        box.addView(userInput, ulp);

        final EditText passInput = new EditText(this);
        passInput.setHint("Password");
        passInput.setHintTextColor(Color.parseColor("#64748B"));
        passInput.setTextColor(Color.WHITE);
        passInput.setTextSize(14);
        passInput.setSingleLine(true);
        passInput.setInputType(InputType.TYPE_CLASS_TEXT | InputType.TYPE_TEXT_VARIATION_PASSWORD);
        passInput.setBackground(bg(0xFF1E293B, 0xFF334155, 10));
        passInput.setPadding(dp(12), dp(10), dp(12), dp(10));
        LinearLayout.LayoutParams plp = new LinearLayout.LayoutParams(-1, -2);
        plp.bottomMargin = dp(12);
        box.addView(passInput, plp);

        final AlertDialog dlg = new AlertDialog.Builder(this)
                .setTitle("Akun MaximGimang")
                .setView(box)
                .create();

        LinearLayout btnRow = new LinearLayout(this);
        btnRow.setOrientation(LinearLayout.HORIZONTAL);

        Button loginBtn = new Button(this);
        loginBtn.setText("LOGIN");
        loginBtn.setTextColor(Color.parseColor("#0B1324"));
        loginBtn.setTypeface(Typeface.DEFAULT_BOLD);
        loginBtn.setBackground(bg(0xFFA8C7FA, 0, 18));
        loginBtn.setOnClickListener(new View.OnClickListener() {
            @Override public void onClick(View v) {
                dlg.dismiss();
                submitSpreadsheetAuth("login", userInput.getText().toString().trim(),
                        passInput.getText().toString().trim(), hwid,
                        avatarTv, profNameTv, profSubTv, planBadgeTv, authActionBtn, signOutBtn);
            }
        });

        Button regBtn = new Button(this);
        regBtn.setText("REGISTER");
        regBtn.setTextColor(Color.WHITE);
        regBtn.setTypeface(Typeface.DEFAULT_BOLD);
        regBtn.setBackground(bg(0xFF16A34A, 0, 18));
        regBtn.setOnClickListener(new View.OnClickListener() {
            @Override public void onClick(View v) {
                dlg.dismiss();
                submitSpreadsheetAuth("register", userInput.getText().toString().trim(),
                        passInput.getText().toString().trim(), hwid,
                        avatarTv, profNameTv, profSubTv, planBadgeTv, authActionBtn, signOutBtn);
            }
        });

        LinearLayout.LayoutParams b1 = new LinearLayout.LayoutParams(0, dp(40), 1f);
        b1.rightMargin = dp(8);
        btnRow.addView(loginBtn, b1);
        btnRow.addView(regBtn, new LinearLayout.LayoutParams(0, dp(40), 1f));
        box.addView(btnRow);

        dlg.show();
    }

    private void submitSpreadsheetAuth(final String action, final String user, final String pass, final String hwid,
                                       final TextView avatarTv, final TextView profNameTv, final TextView profSubTv,
                                       final TextView planBadgeTv, final Button authActionBtn, final Button signOutBtn) {
        if (user.isEmpty() || pass.isEmpty()) {
            Toast.makeText(this, "Username dan Password wajib diisi!", Toast.LENGTH_SHORT).show();
            return;
        }
        if (DEFAULT_SHEET_URL.contains("DUMMY_DEPLOYMENT_ID")) {
            Toast.makeText(this, "Server masih mode DUMMY — kirim link Web App .gs untuk mengaktifkan login online.", Toast.LENGTH_LONG).show();
            return;
        }
        profSubTv.setText("Menghubungi Google Sheet...");

        new Thread(new Runnable() {
            @Override
            public void run() {
                HttpURLConnection conn = null;
                try {
                    JSONObject payload = new JSONObject();
                    payload.put("action", action);
                    payload.put("username", user);
                    payload.put("password", pass);
                    payload.put("hwid", hwid);

                    URL url = new URL(DEFAULT_SHEET_URL);
                    conn = (HttpURLConnection) url.openConnection();
                    conn.setInstanceFollowRedirects(false);
                    conn.setRequestMethod("POST");
                    conn.setConnectTimeout(15000);
                    conn.setReadTimeout(15000);
                    conn.setDoOutput(true);
                    conn.setRequestProperty("Content-Type", "application/json; charset=UTF-8");

                    OutputStream os = conn.getOutputStream();
                    os.write(payload.toString().getBytes(StandardCharsets.UTF_8));
                    os.flush();
                    os.close();

                    int code = conn.getResponseCode();
                    if (code == 301 || code == 302 || code == 303 || code == 307) {
                        String loc = conn.getHeaderField("Location");
                        conn.disconnect();
                        if (loc != null && !loc.isEmpty()) {
                            conn = (HttpURLConnection) new URL(loc).openConnection();
                            conn.setRequestMethod("GET");
                            conn.setConnectTimeout(15000);
                            conn.setReadTimeout(15000);
                            code = conn.getResponseCode();
                        }
                    }

                    InputStream is = (code >= 200 && code < 400) ? conn.getInputStream() : conn.getErrorStream();
                    if (code == 401 || code == 403 || is == null) {
                        final int finalCode = code;
                        runOnUiThread(new Runnable() {
                            @Override
                            public void run() {
                                String err = "HTTP " + finalCode + ": Akses Apps Script ditolak (ubah 'Who has access' jadi Anyone/Siapa saja)";
                                profSubTv.setText(err);
                                Toast.makeText(MainActivity.this, err, Toast.LENGTH_LONG).show();
                            }
                        });
                        return;
                    }
                    BufferedReader br = new BufferedReader(new InputStreamReader(is, StandardCharsets.UTF_8));
                    StringBuilder sb = new StringBuilder();
                    String line;
                    while ((line = br.readLine()) != null) sb.append(line);
                    br.close();

                    String rawBody = sb.toString().trim();
                    if (rawBody.startsWith("<")) {
                        runOnUiThread(new Runnable() {
                            @Override
                            public void run() {
                                String err = "Server mengembalikan HTML (cek izin Deploy Web App = Siapa saja)";
                                profSubTv.setText(err);
                                Toast.makeText(MainActivity.this, err, Toast.LENGTH_LONG).show();
                            }
                        });
                        return;
                    }

                    JSONObject res = new JSONObject(rawBody);
                    final boolean ok = res.optBoolean("ok", false);
                    final String msg = res.optString("msg", ok ? "Berhasil" : "Gagal");

                    runOnUiThread(new Runnable() {
                        @Override
                        public void run() {
                            if (ok) {
                                getSharedPreferences("maxim_prefs", MODE_PRIVATE).edit()
                                        .putString("auth_user", user).apply();
                                avatarTv.setText(user.substring(0, 1).toUpperCase());
                                profNameTv.setText(user);
                                profSubTv.setText("Akun Terhubung • Google Sheet");
                                planBadgeTv.setText("ACTIVE");
                                authActionBtn.setText("Ganti Akun / Upgrade VIP");
                                signOutBtn.setVisibility(View.VISIBLE);
                            } else {
                                profSubTv.setText("Gagal: " + msg);
                            }
                            Toast.makeText(MainActivity.this, msg, Toast.LENGTH_LONG).show();
                        }
                    });
                } catch (final Exception e) {
                    runOnUiThread(new Runnable() {
                        @Override
                        public void run() {
                            profSubTv.setText("Error: " + e.getMessage());
                        }
                    });
                } finally {
                    if (conn != null) conn.disconnect();
                }
            }
        }).start();
    }
}
