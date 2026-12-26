package com.maximgimang.injektor;

import android.Manifest;
import android.app.Activity;
import android.content.Intent;
import android.content.pm.PackageManager;
import android.database.Cursor;
import android.graphics.Color;
import android.graphics.Typeface;
import android.graphics.drawable.GradientDrawable;
import android.net.Uri;
import android.os.Build;
import android.os.Bundle;
import android.os.Environment;
import android.provider.DocumentsContract;
import android.provider.OpenableColumns;
import android.provider.Settings;
import android.text.Editable;
import android.text.TextWatcher;
import android.view.Gravity;
import android.view.View;
import android.view.ViewGroup;
import android.widget.AdapterView;
import android.widget.ArrayAdapter;
import android.widget.Button;
import android.widget.EditText;
import android.widget.LinearLayout;
import android.widget.ListView;
import android.widget.ScrollView;
import android.widget.Spinner;
import android.widget.TextView;
import android.widget.Toast;

import java.io.BufferedReader;
import java.io.File;
import java.io.FileOutputStream;
import java.io.InputStream;
import java.io.InputStreamReader;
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
        root.setBackgroundColor(Color.parseColor("#0F172A"));
        root.setPadding(dp(16), dp(18), dp(16), dp(14));

        TextView header = new TextView(this);
        header.setText("MaximGimang Injektor");
        header.setTextColor(Color.parseColor("#38BDF8"));
        header.setTextSize(20);
        header.setTypeface(Typeface.DEFAULT_BOLD);
        root.addView(header);

        // Mode Switcher: KATALOG | NON-ROOT | + ADD MANUAL
        final LinearLayout catalogContainer = new LinearLayout(this);
        catalogContainer.setOrientation(LinearLayout.VERTICAL);

        final LinearLayout nonRootModeContainer = new LinearLayout(this);
        nonRootModeContainer.setOrientation(LinearLayout.VERTICAL);
        nonRootModeContainer.setVisibility(View.GONE);

        final LinearLayout rootModeContainer = new LinearLayout(this);
        rootModeContainer.setOrientation(LinearLayout.VERTICAL);
        rootModeContainer.setVisibility(View.GONE);

        LinearLayout appModeRow = new LinearLayout(this);
        appModeRow.setOrientation(LinearLayout.HORIZONTAL);
        LinearLayout.LayoutParams amrlp = new LinearLayout.LayoutParams(-1, -2);
        amrlp.topMargin = dp(8);
        amrlp.bottomMargin = dp(8);

        final Button tabCatalogBtn = new Button(this);
        tabCatalogBtn.setText("KATALOG");
        tabCatalogBtn.setTextColor(Color.WHITE);
        tabCatalogBtn.setTextSize(11);
        tabCatalogBtn.setTypeface(Typeface.DEFAULT_BOLD);
        tabCatalogBtn.setBackground(bg(0xFF0284C7, 0xFF38BDF8, 8));

        final Button tabNonRootBtn = new Button(this);
        tabNonRootBtn.setText("NON-ROOT");
        tabNonRootBtn.setTextColor(Color.parseColor("#CBD5E1"));
        tabNonRootBtn.setTextSize(11);
        tabNonRootBtn.setTypeface(Typeface.DEFAULT_BOLD);
        tabNonRootBtn.setBackground(bg(0xFF1E293B, 0xFF334155, 8));

        final Button tabManualBtn = new Button(this);
        tabManualBtn.setText("+ ADD MANUAL");
        tabManualBtn.setTextColor(Color.parseColor("#CBD5E1"));
        tabManualBtn.setTextSize(11);
        tabManualBtn.setTypeface(Typeface.DEFAULT_BOLD);
        tabManualBtn.setBackground(bg(0xFF1E293B, 0xFF334155, 8));

        tabCatalogBtn.setOnClickListener(new View.OnClickListener() {
            @Override public void onClick(View v) {
                catalogContainer.setVisibility(View.VISIBLE);
                nonRootModeContainer.setVisibility(View.GONE);
                rootModeContainer.setVisibility(View.GONE);
                tabCatalogBtn.setBackground(bg(0xFF0284C7, 0xFF38BDF8, 8));
                tabCatalogBtn.setTextColor(Color.WHITE);
                tabNonRootBtn.setBackground(bg(0xFF1E293B, 0xFF334155, 8));
                tabNonRootBtn.setTextColor(Color.parseColor("#CBD5E1"));
                tabManualBtn.setBackground(bg(0xFF1E293B, 0xFF334155, 8));
                tabManualBtn.setTextColor(Color.parseColor("#CBD5E1"));
            }
        });
        tabNonRootBtn.setOnClickListener(new View.OnClickListener() {
            @Override public void onClick(View v) {
                catalogContainer.setVisibility(View.GONE);
                nonRootModeContainer.setVisibility(View.VISIBLE);
                rootModeContainer.setVisibility(View.GONE);
                tabNonRootBtn.setBackground(bg(0xFF0F766E, 0xFF14B8A6, 8));
                tabNonRootBtn.setTextColor(Color.WHITE);
                tabCatalogBtn.setBackground(bg(0xFF1E293B, 0xFF334155, 8));
                tabCatalogBtn.setTextColor(Color.parseColor("#CBD5E1"));
                tabManualBtn.setBackground(bg(0xFF1E293B, 0xFF334155, 8));
                tabManualBtn.setTextColor(Color.parseColor("#CBD5E1"));
            }
        });
        tabManualBtn.setOnClickListener(new View.OnClickListener() {
            @Override public void onClick(View v) {
                catalogContainer.setVisibility(View.GONE);
                nonRootModeContainer.setVisibility(View.GONE);
                rootModeContainer.setVisibility(View.VISIBLE);
                tabManualBtn.setBackground(bg(0xFF7C3AED, 0xFFA78BFA, 8));
                tabManualBtn.setTextColor(Color.WHITE);
                tabCatalogBtn.setBackground(bg(0xFF1E293B, 0xFF334155, 8));
                tabCatalogBtn.setTextColor(Color.parseColor("#CBD5E1"));
                tabNonRootBtn.setBackground(bg(0xFF1E293B, 0xFF334155, 8));
                tabNonRootBtn.setTextColor(Color.parseColor("#CBD5E1"));
            }
        });

        LinearLayout.LayoutParams tlp1 = new LinearLayout.LayoutParams(0, dp(38), 1f);
        tlp1.rightMargin = dp(5);
        LinearLayout.LayoutParams tlp2 = new LinearLayout.LayoutParams(0, dp(38), 1f);
        tlp2.rightMargin = dp(5);
        appModeRow.addView(tabCatalogBtn, tlp1);
        appModeRow.addView(tabNonRootBtn, tlp2);
        appModeRow.addView(tabManualBtn, new LinearLayout.LayoutParams(0, dp(38), 1.15f));
        root.addView(appModeRow, amrlp);

        // Catalog Tab Content
        ScrollView catScroll = new ScrollView(this);
        LinearLayout catList = new LinearLayout(this);
        catList.setOrientation(LinearLayout.VERTICAL);
        catScroll.addView(catList);

        addCatalogCard(catList, "Survival RPG (Multi Space)", "com.multi.space.bridge",
                "asset://libTool.so", true, "NON-ROOT",
                "ESP, MultiDmg, Fast Attack, Range, Crit Boost, Unli Durable");
        addCatalogCard(catList, "Rumble Stars / CR Game (Multi Space)", "com.moco.crgame",
                "asset://libTool.so", true, "NON-ROOT",
                "Auto Shoot Goal, Unli Stamina, Unli Sprint (libTool.so)");
        addCatalogCard(catList, "Survival RPG: Island Escape", "com.action.survival.craft.rpg",
                "asset://libmod_survivalrpg_ext.so", false, "ROOT",
                "ESP, MultiDmg, Fast Attack, Range, Crit Boost, Unli Durable");
        addCatalogCard(catList, "Rumble Stars / CR Game", "com.moco.crgame",
                "asset://libmod_crgame_ext.so", false, "ROOT",
                "Auto Shoot Goal, Unli Stamina, Unli Sprint, Anti Report");
        addCatalogCard(catList, "Arena of Valor (ID)", "com.garena.game.kgid",
                "asset://libmod_aov_ext.so", false, "ROOT",
                "ESP Hero, Map Avatar, FOV Zoom");
        addCatalogCard(catList, "Honor of Kings (Global)", "com.levelinfinite.sgameGlobal",
                "asset://libmod_hok_ext.so", false, "ROOT",
                "Maphack");
        addCatalogCard(catList, "Last Island of Survival", "com.hero.lastday.survive.and",
                "asset://libmod_lastisle_ext.so", false, "ROOT",
                "ESP, Aim Assist, No Recoil, Fast Gather");
        addCatalogCard(catList, "Polygun Arena", "com.polygun.arena",
                "asset://libmod_polygun_ext.so", false, "ROOT",
                "ESP, Aim Assist, Auto HS, Unli Ammo");
        addCatalogCard(catList, "Sausage Man", "com.sofunny.Sausage",
                "asset://libmod_sausage_ext.so", false, "ROOT",
                "ESP, Aim Assist, No Recoil");
        addCatalogCard(catList, "LuvPlace", "com.katkit.luvplace",
                "asset://libmod_luvplace_ext.so", false, "ROOT",
                "Auto Fill Notes, Always Perfect, Fever, Skip Ads");

        catalogContainer.addView(catScroll, new LinearLayout.LayoutParams(-1, 0, 1f));

        Button catStopBtn = new Button(this);
        catStopBtn.setText("STOP OVERLAY");
        catStopBtn.setTextColor(Color.WHITE);
        catStopBtn.setTypeface(Typeface.DEFAULT_BOLD);
        catStopBtn.setBackground(bg(0xFFDC2626, 0, 8));
        catStopBtn.setOnClickListener(new View.OnClickListener() {
            @Override public void onClick(View v) {
                stopService(new Intent(MainActivity.this, OverlayService.class));
                Toast.makeText(MainActivity.this, "Overlay dihentikan", Toast.LENGTH_SHORT).show();
            }
        });
        LinearLayout.LayoutParams cslp = new LinearLayout.LayoutParams(-1, dp(44));
        cslp.topMargin = dp(8);
        catalogContainer.addView(catStopBtn, cslp);
        root.addView(catalogContainer, new LinearLayout.LayoutParams(-1, 0, 1f));

        // Root Status Banner
        LinearLayout rootRow = new LinearLayout(this);
        rootRow.setOrientation(LinearLayout.HORIZONTAL);
        rootRow.setGravity(Gravity.CENTER_VERTICAL);
        rootRow.setBackground(bg(0xFF1E293B, 0xFF334155, 8));
        rootRow.setPadding(dp(10), dp(8), dp(10), dp(8));
        LinearLayout.LayoutParams rlp = new LinearLayout.LayoutParams(-1, -2);
        rlp.topMargin = dp(4);
        rlp.bottomMargin = dp(8);

        rootStatusText = new TextView(this);
        rootStatusText.setText("Root: Mengecek...");
        rootStatusText.setTextColor(Color.parseColor("#FBBF24"));
        rootStatusText.setTextSize(12);
        rootStatusText.setTypeface(Typeface.DEFAULT_BOLD);

        Button checkRootBtn = new Button(this);
        checkRootBtn.setText("Cek Root");
        checkRootBtn.setTextColor(Color.WHITE);
        checkRootBtn.setTextSize(11);
        checkRootBtn.setBackground(bg(0xFF334155, 0xFF64748B, 6));
        checkRootBtn.setOnClickListener(new View.OnClickListener() {
            @Override
            public void onClick(View v) {
                checkRootAndBinary();
            }
        });

        rootRow.addView(rootStatusText, new LinearLayout.LayoutParams(0, -2, 1f));
        rootRow.addView(checkRootBtn, new LinearLayout.LayoutParams(-2, dp(34)));
        rootModeContainer.addView(rootRow, rlp);

        // Permission row
        LinearLayout permRow = new LinearLayout(this);
        permRow.setOrientation(LinearLayout.HORIZONTAL);
        Button permOverlayBtn = new Button(this);
        permOverlayBtn.setText("Izin Overlay");
        permOverlayBtn.setTextColor(Color.WHITE);
        permOverlayBtn.setTextSize(12);
        permOverlayBtn.setBackground(bg(0xFF334155, 0, 6));
        permOverlayBtn.setOnClickListener(new View.OnClickListener() {
            @Override
            public void onClick(View v) {
                requestOverlayPerm();
            }
        });

        Button permStorageBtn = new Button(this);
        permStorageBtn.setText("Izin Storage");
        permStorageBtn.setTextColor(Color.WHITE);
        permStorageBtn.setTextSize(12);
        permStorageBtn.setBackground(bg(0xFF334155, 0, 6));
        permStorageBtn.setOnClickListener(new View.OnClickListener() {
            @Override
            public void onClick(View v) {
                requestStoragePerm();
            }
        });

        LinearLayout.LayoutParams pl1 = new LinearLayout.LayoutParams(0, dp(38), 1f);
        pl1.rightMargin = dp(6);
        permRow.addView(permOverlayBtn, pl1);

        LinearLayout.LayoutParams pl2 = new LinearLayout.LayoutParams(0, dp(38), 1f);
        pl2.rightMargin = dp(6);
        permRow.addView(permStorageBtn, pl2);

        Button permAllBtn = new Button(this);
        permAllBtn.setText("Cek Izin");
        permAllBtn.setTextColor(Color.WHITE);
        permAllBtn.setTextSize(12);
        permAllBtn.setBackground(bg(0xFF0284C7, 0, 6));
        permAllBtn.setOnClickListener(new View.OnClickListener() {
            @Override
            public void onClick(View v) {
                checkAndRequestAllPerms();
            }
        });
        permRow.addView(permAllBtn, new LinearLayout.LayoutParams(0, dp(38), 0.9f));
        root.addView(permRow);

        // Search Bar with Magnifying Glass (🔍) Button
        LinearLayout searchRow = new LinearLayout(this);
        searchRow.setOrientation(LinearLayout.HORIZONTAL);
        searchRow.setGravity(Gravity.CENTER_VERTICAL);
        LinearLayout.LayoutParams slp = new LinearLayout.LayoutParams(-1, -2);
        slp.topMargin = dp(10);

        searchInput = new EditText(this);
        searchInput.setHint("Cari com.* (contoh: westland / niantic)...");
        searchInput.setHintTextColor(Color.parseColor("#64748B"));
        searchInput.setTextColor(Color.WHITE);
        searchInput.setTextSize(14);
        searchInput.setSingleLine(true);
        searchInput.setBackground(bg(0xFF1E293B, 0xFF334155, 8));
        searchInput.setPadding(dp(12), dp(10), dp(12), dp(10));

        Button searchIconBtn = new Button(this);
        searchIconBtn.setText("\uD83D\uDD0D");
        searchIconBtn.setTextSize(16);
        searchIconBtn.setTextColor(Color.WHITE);
        searchIconBtn.setBackground(bg(0xFF0284C7, 0, 8));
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
        rootModeContainer.addView(searchRow, slp);

        // Mode Toggle + Refresh
        LinearLayout modeRow = new LinearLayout(this);
        modeRow.setOrientation(LinearLayout.HORIZONTAL);
        modeRow.setPadding(0, dp(8), 0, dp(8));

        final Button modeBtn = new Button(this);
        modeBtn.setText("List: Installed (Auto-Launch)");
        modeBtn.setTextColor(Color.WHITE);
        modeBtn.setTextSize(12);
        modeBtn.setBackground(bg(0xFF1E293B, 0xFF38BDF8, 6));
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
        refreshBtn.setTextColor(Color.WHITE);
        refreshBtn.setTextSize(12);
        refreshBtn.setBackground(bg(0xFF0284C7, 0, 6));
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
        rootModeContainer.addView(modeRow);

        // Process ListView with high-contrast custom rows
        procListView = new ListView(this);
        procListView.setBackground(bg(0xFF020617, 0xFF1E293B, 8));
        procAdapter = new ArrayAdapter<ProcItem>(this, android.R.layout.simple_list_item_1, filteredProcs) {
            @Override
            public View getView(int position, View convertView, ViewGroup parent) {
                TextView tv = (TextView) super.getView(position, convertView, parent);
                ProcItem item = getItem(position);
                boolean isSelected = selectedProc != null && item != null
                        && selectedProc.pkg.equals(item.pkg) && selectedProc.pid == item.pid;
                tv.setTextColor(isSelected ? Color.parseColor("#38BDF8") : Color.WHITE);
                tv.setBackgroundColor(isSelected ? Color.parseColor("#1E293B") : Color.TRANSPARENT);
                tv.setTextSize(13);
                tv.setPadding(dp(12), dp(10), dp(12), dp(10));
                return tv;
            }
        };
        procListView.setAdapter(procAdapter);
        rootModeContainer.addView(procListView, new LinearLayout.LayoutParams(-1, 0, 1f));

        selectedText = new TextView(this);
        selectedText.setText("Target: (tap salah satu proses di list)");
        selectedText.setTextColor(Color.parseColor("#FBBF24"));
        selectedText.setTextSize(13);
        selectedText.setPadding(0, dp(8), 0, dp(6));
        rootModeContainer.addView(selectedText);

        // Script Spinner (Add Manual: tidak ada preset fitur bawaan)
        TextView jsLabel = new TextView(this);
        jsLabel.setText("Pilih Modul Manual (.so / .js) - tanpa preset fitur:");
        jsLabel.setTextColor(Color.parseColor("#CBD5E1"));
        jsLabel.setTextSize(12);
        rootModeContainer.addView(jsLabel);

        LinearLayout jsRow = new LinearLayout(this);
        jsRow.setOrientation(LinearLayout.HORIZONTAL);
        jsRow.setGravity(Gravity.CENTER_VERTICAL);
        LinearLayout.LayoutParams jrlp = new LinearLayout.LayoutParams(-1, -2);
        jrlp.topMargin = dp(4);
        jrlp.bottomMargin = dp(10);

        scriptSpinner = new Spinner(this);
        scriptSpinner.setBackground(bg(0xFF1E293B, 0xFF334155, 6));
        scriptAdapter = new ArrayAdapter<>(this, android.R.layout.simple_spinner_dropdown_item, scriptNames);
        scriptSpinner.setAdapter(scriptAdapter);

        Button browseBtn = new Button(this);
        browseBtn.setText("Browse");
        browseBtn.setTextColor(Color.WHITE);
        browseBtn.setTextSize(12);
        browseBtn.setBackground(bg(0xFF7C3AED, 0, 6));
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
        rootModeContainer.addView(jsRow, jrlp);

        // Inject & Stop Buttons
        LinearLayout actionRow = new LinearLayout(this);
        actionRow.setOrientation(LinearLayout.HORIZONTAL);

        Button injectBtn = new Button(this);
        injectBtn.setText("INJECT & OVERLAY");
        injectBtn.setTextColor(Color.WHITE);
        injectBtn.setTypeface(Typeface.DEFAULT_BOLD);
        injectBtn.setBackground(bg(0xFF16A34A, 0, 8));
        injectBtn.setOnClickListener(new View.OnClickListener() {
            @Override
            public void onClick(View v) {
                startInjectOverlay();
            }
        });

        Button stopBtn = new Button(this);
        stopBtn.setText("STOP INJECTOR");
        stopBtn.setTextColor(Color.WHITE);
        stopBtn.setTypeface(Typeface.DEFAULT_BOLD);
        stopBtn.setBackground(bg(0xFFDC2626, 0, 8));
        stopBtn.setOnClickListener(new View.OnClickListener() {
            @Override
            public void onClick(View v) {
                stopService(new Intent(MainActivity.this, OverlayService.class));
                Toast.makeText(MainActivity.this, "MaximGimang Injektor dihentikan", Toast.LENGTH_SHORT).show();
            }
        });

        LinearLayout.LayoutParams al1 = new LinearLayout.LayoutParams(0, dp(48), 1.4f);
        al1.rightMargin = dp(8);
        actionRow.addView(injectBtn, al1);
        actionRow.addView(stopBtn, new LinearLayout.LayoutParams(0, dp(48), 1f));
        rootModeContainer.addView(actionRow);

        root.addView(rootModeContainer, new LinearLayout.LayoutParams(-1, 0, 1f));

        // Non-Root Mode UI (Multi Space Bridge)
        TextView nrCard = new TextView(this);
        nrCard.setText("Mode Non-Root (Multi Space Bridge)\n\n"
                + "1. Klik 'Export libTool.so' (simpan ke Download/libTool.so)\n"
                + "2. Pasang libTool.so ke folder lib/arm64-v8a/ APK Loader Multi Space\n"
                + "3. Klik 'Mulai Overlay (Non-Root)' lalu buka game di dalam Multi Space\n\n"
                + "Catatan: Jika libTool.so sudah terpasang di Loader, langsung klik 'Mulai Overlay'.");
        nrCard.setTextColor(Color.parseColor("#E2E8F0"));
        nrCard.setTextSize(13);
        nrCard.setBackground(bg(0xFF1E293B, 0xFF334155, 8));
        nrCard.setPadding(dp(14), dp(14), dp(14), dp(14));
        LinearLayout.LayoutParams nclp = new LinearLayout.LayoutParams(-1, -2);
        nclp.topMargin = dp(10);
        nclp.bottomMargin = dp(12);
        nonRootModeContainer.addView(nrCard, nclp);

        Button exportLibBtn = new Button(this);
        exportLibBtn.setText("EXPORT libTool.so KE DOWNLOAD");
        exportLibBtn.setTextColor(Color.WHITE);
        exportLibBtn.setTypeface(Typeface.DEFAULT_BOLD);
        exportLibBtn.setBackground(bg(0xFF0284C7, 0, 8));
        exportLibBtn.setOnClickListener(new View.OnClickListener() {
            @Override public void onClick(View v) {
                exportLibToolToDownload();
            }
        });
        LinearLayout.LayoutParams elp = new LinearLayout.LayoutParams(-1, dp(48));
        elp.bottomMargin = dp(10);
        nonRootModeContainer.addView(exportLibBtn, elp);

        Button startNrBtn = new Button(this);
        startNrBtn.setText("MULAI OVERLAY (NON-ROOT BRIDGE)");
        startNrBtn.setTextColor(Color.WHITE);
        startNrBtn.setTypeface(Typeface.DEFAULT_BOLD);
        startNrBtn.setBackground(bg(0xFF16A34A, 0, 8));
        startNrBtn.setOnClickListener(new View.OnClickListener() {
            @Override public void onClick(View v) {
                startNonRootBridgeOverlay("com.multi.space.bridge");
            }
        });
        LinearLayout.LayoutParams snlp = new LinearLayout.LayoutParams(-1, dp(50));
        snlp.bottomMargin = dp(10);
        nonRootModeContainer.addView(startNrBtn, snlp);

        Button stopNrBtn = new Button(this);
        stopNrBtn.setText("STOP OVERLAY");
        stopNrBtn.setTextColor(Color.WHITE);
        stopNrBtn.setTypeface(Typeface.DEFAULT_BOLD);
        stopNrBtn.setBackground(bg(0xFFDC2626, 0, 8));
        stopNrBtn.setOnClickListener(new View.OnClickListener() {
            @Override public void onClick(View v) {
                stopService(new Intent(MainActivity.this, OverlayService.class));
                Toast.makeText(MainActivity.this, "Overlay dihentikan", Toast.LENGTH_SHORT).show();
            }
        });
        nonRootModeContainer.addView(stopNrBtn, new LinearLayout.LayoutParams(-1, dp(46)));

        root.addView(nonRootModeContainer, new LinearLayout.LayoutParams(-1, 0, 1f));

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

        checkRootAndBinary();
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
                            rootStatusText.setText("Root: TIDAK ADA / DITOLAK (Wajib Root!)");
                            rootStatusText.setTextColor(Color.parseColor("#EF4444"));
                        } else if (!finalBin) {
                            rootStatusText.setText("Root: OK | Native .so Injector: SIAP (Built-in)");
                            rootStatusText.setTextColor(Color.parseColor("#22C55E"));
                        } else {
                            rootStatusText.setText("Root: TERDETEKSI (uid=0) | Native .so Injector: SIAP");
                            rootStatusText.setTextColor(Color.parseColor("#22C55E"));
                        }
                        loadProcesses();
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
                                final String script, final boolean isNonRoot, String badge, String features) {
        LinearLayout card = new LinearLayout(this);
        card.setOrientation(LinearLayout.VERTICAL);
        card.setBackground(bg(0xFF1E293B, 0xFF334155, 10));
        card.setPadding(dp(12), dp(10), dp(12), dp(10));
        LinearLayout.LayoutParams clp = new LinearLayout.LayoutParams(-1, -2);
        clp.bottomMargin = dp(8);

        LinearLayout topRow = new LinearLayout(this);
        topRow.setOrientation(LinearLayout.HORIZONTAL);
        topRow.setGravity(Gravity.CENTER_VERTICAL);

        TextView tvTitle = new TextView(this);
        tvTitle.setText(title);
        tvTitle.setTextColor(Color.WHITE);
        tvTitle.setTextSize(14);
        tvTitle.setTypeface(Typeface.DEFAULT_BOLD);
        topRow.addView(tvTitle, new LinearLayout.LayoutParams(0, -2, 1f));

        TextView tvBadge = new TextView(this);
        tvBadge.setText(badge);
        tvBadge.setTextColor(Color.WHITE);
        tvBadge.setTextSize(10);
        tvBadge.setTypeface(Typeface.DEFAULT_BOLD);
        tvBadge.setPadding(dp(8), dp(3), dp(8), dp(3));
        tvBadge.setBackground(bg(isNonRoot ? 0xFF0F766E : 0xFF0284C7, 0, 6));
        topRow.addView(tvBadge);
        card.addView(topRow);

        TextView tvPkg = new TextView(this);
        tvPkg.setText(pkg);
        tvPkg.setTextColor(Color.parseColor("#94A3B8"));
        tvPkg.setTextSize(11);
        card.addView(tvPkg);

        TextView tvFeat = new TextView(this);
        tvFeat.setText("Fitur: " + features);
        tvFeat.setTextColor(Color.parseColor("#CBD5E1"));
        tvFeat.setTextSize(11);
        tvFeat.setPadding(0, dp(4), 0, dp(8));
        card.addView(tvFeat);

        Button launchBtn = new Button(this);
        launchBtn.setText(isNonRoot ? "MULAI NON-ROOT BRIDGE" : "JALANKAN MOD");
        launchBtn.setTextColor(Color.WHITE);
        launchBtn.setTextSize(12);
        launchBtn.setTypeface(Typeface.DEFAULT_BOLD);
        launchBtn.setBackground(bg(isNonRoot ? 0xFF16A34A : 0xFF2563EB, 0, 6));
        launchBtn.setOnClickListener(new View.OnClickListener() {
            @Override public void onClick(View v) {
                if (isNonRoot) {
                    startNonRootBridgeOverlay(pkg);
                } else {
                    startCatalogRootMod(pkg, script, title);
                }
            }
        });
        card.addView(launchBtn, new LinearLayout.LayoutParams(-1, dp(38)));
        parent.addView(card, clp);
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
}
