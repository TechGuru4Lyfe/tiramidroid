package io.github.techguru4lyfe.tiramidroid;

import android.annotation.SuppressLint;
import android.app.Activity;
import android.app.AlertDialog;
import android.content.Intent;
import android.content.res.ColorStateList;
import android.graphics.Color;
import android.graphics.Insets;
import android.graphics.drawable.GradientDrawable;
import android.graphics.drawable.RippleDrawable;
import android.os.Build;
import android.os.Bundle;
import android.util.DisplayMetrics;
import android.view.Gravity;
import android.view.MotionEvent;
import android.view.View;
import android.view.ViewGroup;
import android.view.WindowInsets;
import android.view.WindowInsetsController;
import android.view.WindowManager;
import android.widget.FrameLayout;
import android.widget.ImageView;
import android.widget.LinearLayout;
import android.widget.ProgressBar;
import android.widget.ScrollView;
import android.widget.TextView;
import android.window.OnBackInvokedDispatcher;
import java.io.File;

public final class MainActivity extends Activity {
    private int bg, card, ink, dim, accent, onAccent;
    private FrameLayout root;
    private Engine engine;
    private boolean resumed, busy;

    @Override protected void onCreate(Bundle b) {
        super.onCreate(b);
        colors();
        getWindow().getAttributes().layoutInDisplayCutoutMode = WindowManager.LayoutParams.LAYOUT_IN_DISPLAY_CUTOUT_MODE_SHORT_EDGES;
        root = new FrameLayout(this);
        root.setBackgroundColor(bg);
        root.setOnApplyWindowInsetsListener((v, in) -> { pad(in); return in; });
        setContentView(root);
        if (Build.VERSION.SDK_INT >= 30) getWindow().setDecorFitsSystemWindows(false);
        if (Build.VERSION.SDK_INT >= 33)
            getOnBackInvokedDispatcher().registerOnBackInvokedCallback(OnBackInvokedDispatcher.PRIORITY_DEFAULT, this::back);
        home();
    }

    /** Like Android 13 itself: the app takes the colors of the wallpaper. */
    private void colors() {
        bg = 0xff0f1511; card = 0xff1d2620; ink = 0xffe1e9e2; dim = 0xffa7b3aa; accent = 0xff9fd6ae; onAccent = 0xff0a3819;
        if (Build.VERSION.SDK_INT >= 31) {
            bg = getColor(android.R.color.system_neutral1_900);
            card = getColor(android.R.color.system_neutral2_800);
            ink = getColor(android.R.color.system_neutral1_50);
            dim = getColor(android.R.color.system_neutral2_300);
            accent = getColor(android.R.color.system_accent1_200);
            onAccent = getColor(android.R.color.system_accent1_800);
        }
    }

    @SuppressWarnings("deprecation") private void pad(WindowInsets in) {
        if (Build.VERSION.SDK_INT >= 30) {
            Insets i = in.getInsets(WindowInsets.Type.systemBars() | WindowInsets.Type.displayCutout());
            root.setPadding(i.left, i.top, i.right, i.bottom);
        } else root.setPadding(0, in.getSystemWindowInsetTop(), 0, in.getSystemWindowInsetBottom());
    }

    private int dp(float v) { return Math.round(v * getResources().getDisplayMetrics().density); }

    @SuppressLint("GestureBackNavigation") @SuppressWarnings("deprecation") @Override public void onBackPressed() { back(); }

    private void back() {
        Engine e = engine;
        if (e != null) { e.key(Engine.KEY_BACK, true); root.postDelayed(() -> e.key(Engine.KEY_BACK, false), 60); }
        else if (!busy) finish();
    }

    private TextView text(CharSequence s, float size, int color) {
        TextView t = new TextView(this);
        t.setText(s);
        t.setTextSize(size);
        t.setTextColor(color);
        return t;
    }

    private TextView pill(int name, int color, int on, float size) {
        TextView t = text(getString(name), size, on);
        t.setGravity(Gravity.CENTER);
        t.setSingleLine();
        GradientDrawable g = new GradientDrawable();
        g.setColor(color);
        g.setCornerRadius(dp(28));
        t.setBackground(new RippleDrawable(ColorStateList.valueOf(0x33000000 | on & 0xffffff), g, g));
        return t;
    }

    private static LinearLayout.LayoutParams line(int height, int top) {
        LinearLayout.LayoutParams p = new LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, height);
        p.topMargin = top;
        return p;
    }

    /* ---- start page ---- */
    private LinearLayout page() {
        root.removeAllViews();
        root.setBackgroundColor(bg);
        LinearLayout l = new LinearLayout(this);
        l.setOrientation(LinearLayout.VERTICAL);
        l.setGravity(Gravity.CENTER);
        l.setPadding(dp(28), 0, dp(28), 0);
        ImageView logo = new ImageView(this);
        logo.setImageResource(R.drawable.ic_fg);
        logo.setImageTintList(ColorStateList.valueOf(accent));
        l.addView(logo, new LinearLayout.LayoutParams(dp(190), dp(190)));
        TextView t = text(getString(R.string.title), 32, ink);
        t.setGravity(Gravity.CENTER);
        l.addView(t);
        root.addView(l);
        return l;
    }

    private void home() {
        busy = false;
        bars(true);
        getWindow().clearFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON);
        boolean ready = Installer.ready(Engine.imageDir(this));
        LinearLayout l = page();
        TextView s = text(ready ? getString(R.string.intro_ready) : getString(R.string.intro_new, Installer.SIZE >> 20), 15, dim);
        s.setGravity(Gravity.CENTER);
        l.addView(s, line(ViewGroup.LayoutParams.WRAP_CONTENT, dp(10)));
        TextView go = pill(ready ? R.string.start : R.string.download, accent, onAccent, 17);
        go.setOnClickListener(v -> { if (ready) boot(); else askDownload(); });
        l.addView(go, line(dp(56), dp(32)));
        if (new File(Engine.dataDir(this), "made").exists()) {
            TextView w = pill(R.string.wipe, card, ink, 15);
            w.setOnClickListener(v -> wipe());
            l.addView(w, line(dp(48), dp(12)));
        }
    }

    private void wipe() {
        new AlertDialog.Builder(this).setMessage(R.string.wipe_ask).setNegativeButton(android.R.string.cancel, null)
                .setPositiveButton(R.string.wipe_do, (x, y) -> {
                    File[] f = Engine.dataDir(this).listFiles();
                    if (f != null) for (File k : f) k.delete();
                    home();
                }).show();
    }

    private void askDownload() {
        if (getFilesDir().getUsableSpace() < Installer.NEEDED) {
            new AlertDialog.Builder(this).setMessage(getString(R.string.no_space, Installer.NEEDED >> 30)).setPositiveButton(android.R.string.ok, null).show();
            return;
        }
        new AlertDialog.Builder(this).setMessage(getString(R.string.download_ask, Installer.SIZE >> 20))
                .setNegativeButton(android.R.string.cancel, null).setPositiveButton(R.string.download_do, (d, i) -> download()).show();
    }

    private void download() {
        busy = true;
        getWindow().addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON);
        LinearLayout l = page();
        TextView s = text("", 15, dim);
        s.setGravity(Gravity.CENTER);
        l.addView(s, line(ViewGroup.LayoutParams.WRAP_CONTENT, dp(10)));
        ProgressBar bar = new ProgressBar(this, null, android.R.attr.progressBarStyleHorizontal);
        bar.setProgressTintList(ColorStateList.valueOf(accent));
        l.addView(bar, line(dp(24), dp(20)));
        int[] names = {R.string.downloading, R.string.checking, R.string.unpacking};
        new Thread(() -> {
            try {
                int[] last = {-1};
                Installer.install(Engine.imageDir(this), (stage, p) -> {
                    if (last[0] == stage * 1000 + p) return;
                    last[0] = stage * 1000 + p;
                    runOnUiThread(() -> { bar.setProgress(p); s.setText(getString(names[stage], p)); });
                });
                runOnUiThread(() -> { if (!isDestroyed()) home(); });
            } catch (Exception e) { runOnUiThread(() -> fail(String.valueOf(e.getMessage()))); }
        }, "install").start();
    }

    private void fail(String why) {
        if (isDestroyed()) return;
        close();
        new AlertDialog.Builder(this).setTitle(R.string.failed).setMessage(why).setPositiveButton(android.R.string.ok, null).show();
    }

    /* ---- running phone ---- */
    private void boot() {
        if (busy) return;
        busy = true;
        getWindow().addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON);
        // the guest's screen: the space above the buttons, 1080 pixels wide, things as large as on this phone
        int availW = root.getWidth(), availH = root.getHeight() - root.getPaddingTop() - dp(56);
        if (availW <= 0 || availH <= 0) { DisplayMetrics m = getResources().getDisplayMetrics(); availW = m.widthPixels; availH = m.heightPixels - dp(100); }
        int w = 1080, h = Math.max(1280, Math.min(2560, (int) (1080L * availH / availW))) & ~7;
        int dpi = Math.max(240, Math.min(560, Math.round(getResources().getDisplayMetrics().densityDpi * 1080f / availW)));
        Engine e = new Engine(this, w, h, dpi);
        engine = e;
        e.pause(!resumed);
        root.removeAllViews();
        root.setBackgroundColor(bg);
        BootPage page = new BootPage(this, ink, dim, accent, getPreferences(MODE_PRIVATE).getLong("boot", 0));
        LinearLayout wait = new LinearLayout(this);
        wait.setOrientation(LinearLayout.VERTICAL);
        wait.setBackgroundColor(bg);
        wait.setClickable(true);        // the hidden screen below must not feel these fingers
        ScrollView scroll = new ScrollView(this);
        scroll.setFillViewport(true);
        page.setPadding(dp(24), dp(24), dp(24), dp(12));
        scroll.addView(page);
        wait.addView(scroll, new LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, 0, 1));
        root.addView(wait);
        new Thread(() -> {
            try {
                e.start(this);
                runOnUiThread(() -> { if (engine == e) show(e, wait, page); });
            } catch (Exception x) { runOnUiThread(() -> { if (engine == e) fail(String.valueOf(x.getMessage())); }); }
        }, "boot").start();
    }

    private void show(Engine e, LinearLayout wait, BootPage page) {
        LinearLayout l = new LinearLayout(this);
        l.setOrientation(LinearLayout.VERTICAL);
        FrameLayout box = new FrameLayout(this);
        box.addView(new ScreenView(this, e), new FrameLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.MATCH_PARENT, Gravity.CENTER));
        l.addView(box, new LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, 0, 1));
        LinearLayout keys = new LinearLayout(this);
        keys.setGravity(Gravity.CENTER);
        keys.addView(hold(R.string.k_power, Engine.KEY_POWER), cell());
        keys.addView(hold(R.string.k_down, Engine.KEY_VOLUME_DOWN), cell());
        keys.addView(hold(R.string.k_up, Engine.KEY_VOLUME_UP), cell());
        TextView off = pill(R.string.k_off, card, ink, 14);
        off.setOnClickListener(v -> new AlertDialog.Builder(this).setMessage(R.string.close_ask).setNegativeButton(android.R.string.cancel, null)
                .setPositiveButton(R.string.k_off, (x, y) -> close()).show());
        keys.addView(off, cell());
        l.addView(keys, new LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, dp(56)));
        root.addView(l, 0);
        LinearLayout tools = new LinearLayout(this);
        TextView peek = pill(R.string.b_peek, card, ink, 14), details = pill(R.string.b_log, card, ink, 14), share = pill(R.string.b_share, card, ink, 14);
        details.setOnClickListener(v -> page.toggleLog());
        share.setOnClickListener(v -> share(e));
        peek.setOnClickListener(v -> reveal(wait));
        peek.setVisibility(View.GONE);
        for (TextView t : new TextView[]{details, share, peek}) tools.addView(t, cell());
        wait.addView(tools, new LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, dp(56)));
        long t0 = e.now();
        root.postDelayed(new Runnable() {
            @Override public void run() {
                if (engine != e) return;
                if (!e.alive()) { crashed(e); return; }
                if (wait.getParent() != null) {
                    page.update(e);
                    if (Gl.frames() > 0) peek.setVisibility(View.VISIBLE);
                    if (e.boot.stage() == Boot.DONE) {
                        getPreferences(MODE_PRIVATE).edit().putLong("boot", e.now() - t0).apply();
                        reveal(wait);
                    }
                }
                root.postDelayed(this, 1000);
            }
        }, 200);
        e.pause(!resumed);
    }

    /** Takes the progress page away; the screen has been drawing behind it all the time. */
    private void reveal(View wait) {
        root.removeView(wait);
        root.setBackgroundColor(Color.BLACK);
        bars(false);
    }

    private void crashed(Engine e) {
        StringBuilder s = new StringBuilder(e.log());
        for (String l : e.boot.tail(6)) s.append("\n").append(l);
        String report = e.report();
        close();
        new AlertDialog.Builder(this).setTitle(R.string.failed).setMessage(s).setPositiveButton(android.R.string.ok, null)
                .setNeutralButton(R.string.b_share, (d, i) -> send(report)).show();
    }

    private void share(Engine e) { send(e.report()); }

    private void send(String report) {
        startActivity(Intent.createChooser(new Intent(Intent.ACTION_SEND).setType("text/plain").putExtra(Intent.EXTRA_TEXT, report), null));
    }

    private LinearLayout.LayoutParams cell() {
        LinearLayout.LayoutParams p = new LinearLayout.LayoutParams(0, dp(48), 1);
        p.setMargins(dp(4), 0, dp(4), 0);
        return p;
    }

    /** Held as long as the finger stays: a long press on power opens the guest's power menu. */
    @SuppressLint("ClickableViewAccessibility") private TextView hold(int name, int key) {
        TextView t = pill(name, card, ink, 14);
        t.setOnTouchListener((v, ev) -> {
            Engine e = engine;
            if (e == null) return false;
            if (ev.getActionMasked() == MotionEvent.ACTION_DOWN) { v.setPressed(true); e.key(key, true); }
            else if (ev.getActionMasked() == MotionEvent.ACTION_UP || ev.getActionMasked() == MotionEvent.ACTION_CANCEL) { v.setPressed(false); e.key(key, false); }
            return true;
        });
        return t;
    }

    private void close() {
        Engine e = engine;
        engine = null;
        home();                         // takes the surface away before the renderer stops
        if (e != null) e.stop();
    }

    @SuppressWarnings("deprecation") private void bars(boolean visible) {
        if (Build.VERSION.SDK_INT >= 30) {
            WindowInsetsController c = getWindow().getInsetsController();
            if (c == null) return;
            c.setSystemBarsBehavior(WindowInsetsController.BEHAVIOR_SHOW_TRANSIENT_BARS_BY_SWIPE);
            if (visible) c.show(WindowInsets.Type.systemBars()); else c.hide(WindowInsets.Type.systemBars());
        } else getWindow().getDecorView().setSystemUiVisibility(visible ? 0 : View.SYSTEM_UI_FLAG_IMMERSIVE_STICKY | View.SYSTEM_UI_FLAG_FULLSCREEN | View.SYSTEM_UI_FLAG_HIDE_NAVIGATION);
    }

    @Override protected void onResume() { super.onResume(); resumed = true; if (engine != null) engine.pause(false); }
    @Override protected void onPause() { super.onPause(); resumed = false; if (engine != null) engine.pause(true); }
    @Override protected void onDestroy() { super.onDestroy(); if (engine != null) engine.stop(); engine = null; }
}
