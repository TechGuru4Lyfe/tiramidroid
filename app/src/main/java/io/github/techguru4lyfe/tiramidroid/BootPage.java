package io.github.techguru4lyfe.tiramidroid;

import android.annotation.SuppressLint;
import android.content.Context;
import android.graphics.Typeface;
import android.text.TextUtils;
import android.text.format.DateUtils;
import android.view.Gravity;
import android.view.View;
import android.widget.LinearLayout;
import android.widget.TextView;

/** Shows how far the virtual phone's start really is: every stage with its time, what it does now, and whether it still moves. */
@SuppressLint("ViewConstructor")
final class BootPage extends LinearLayout {
    private static final int[] NAMES = {R.string.s_kernel, R.string.s_disks, R.string.s_code, R.string.s_core, R.string.s_apps, R.string.s_services, R.string.s_home};

    private final TextView head, status, log;
    private final TextView[] mark = new TextView[NAMES.length], name = new TextView[NAMES.length], time = new TextView[NAMES.length], more = new TextView[NAMES.length];
    private final int ink, dim, accent, bad;
    private final long before;
    private long lastCpu = -1, lastCpuAt, start = -1;
    private int percent = -1;

    /** before: how long the last start took, 0 if there was none */
    BootPage(Context c, int ink, int dim, int accent, long before) {
        super(c);
        this.ink = ink; this.dim = dim; this.accent = accent; this.before = before;
        bad = 0xffffb4a9;
        setOrientation(VERTICAL);
        TextView title = text(26, ink);
        title.setText(R.string.boot_title);
        addView(title);
        head = text(15, dim);
        add(head, 4);
        for (int i = 0; i < NAMES.length; i++) {
            LinearLayout r = new LinearLayout(c);
            r.setGravity(Gravity.CENTER_VERTICAL);
            mark[i] = text(16, dim);
            mark[i].setGravity(Gravity.CENTER);
            r.addView(mark[i], new LayoutParams(dp(28), LayoutParams.WRAP_CONTENT));
            name[i] = text(16, dim);
            name[i].setText(NAMES[i]);
            r.addView(name[i], new LayoutParams(0, LayoutParams.WRAP_CONTENT, 1));
            time[i] = text(14, dim);
            time[i].setPadding(dp(8), 0, 0, 0);
            r.addView(time[i]);
            add(r, i == 0 ? 20 : 10);
            more[i] = text(13, dim);
            more[i].setPadding(dp(28), 0, 0, 0);
            more[i].setVisibility(GONE);
            addView(more[i]);
        }
        status = text(14, dim);
        add(status, 20);
        log = text(10, dim);
        log.setTypeface(Typeface.MONOSPACE);
        log.setVisibility(GONE);
        add(log, 12);
    }

    private int dp(float v) { return Math.round(v * getResources().getDisplayMetrics().density); }

    private TextView text(float size, int color) {
        TextView t = new TextView(getContext());
        t.setTextSize(size);
        t.setTextColor(color);
        return t;
    }

    private void add(View v, int top) {
        LayoutParams p = new LayoutParams(LayoutParams.MATCH_PARENT, LayoutParams.WRAP_CONTENT);
        p.topMargin = dp(top);
        addView(v, p);
    }

    void toggleLog() { log.setVisibility(log.getVisibility() == GONE ? VISIBLE : GONE); }

    private static String clock(long ms) { return DateUtils.formatElapsedTime(Math.max(0, ms) / 1000); }

    private String s(int id, Object... a) { return getContext().getString(id, a); }

    void update(Engine e) {
        Boot b = e.boot;
        long now = e.now();
        if (start < 0) start = now;
        int at = Math.max(0, b.stage());   // the kernel takes a while until its first message
        String h = s(R.string.boot_step, Math.min(NAMES.length, Math.max(1, at + 1)), NAMES.length, clock(now - start));
        head.setText(before > 0 ? h + "\n" + s(R.string.boot_before, clock(before)) : h + "\n" + s(R.string.boot_first));
        for (int i = 0; i < NAMES.length; i++) {
            boolean done = i < at, current = i == at;
            mark[i].setText(done ? "\u2713" : current ? "\u25cf" : "\u25cb");
            mark[i].setTextColor(done || current ? accent : dim);
            name[i].setTextColor(done || current ? ink : dim);
            name[i].setTypeface(null, current ? Typeface.BOLD : Typeface.NORMAL);
            time[i].setText(b.began(i) == 0 ? "" : clock((done ? b.ended(i) : now) - b.began(i)));
            String d = !current ? "" : i == Boot.CODE ? s(R.string.d_code) : i == Boot.APPS && b.apps() > 0 ? s(R.string.d_apps, b.apps(), b.detail()) : b.detail();
            more[i].setText(d);
            more[i].setVisibility(d.isEmpty() ? GONE : VISIBLE);
        }
        long cpu = e.cpuTime();
        if (cpu >= 0 && (lastCpu < 0 || now - lastCpuAt >= 3000)) {
            if (lastCpu >= 0) percent = (int) ((cpu - lastCpu) * 100 / Math.max(1, now - lastCpuAt));
            lastCpu = cpu;
            lastCpuAt = now;
        }
        long silent = (now - b.lastSign()) / 1000;
        boolean idle = percent >= 0 && percent < 5;
        String t;
        if (silent < 20) t = s(R.string.st_ok, silent);
        else if (idle && silent >= 60) t = s(R.string.st_stuck, clock(silent * 1000));
        else t = s(R.string.st_quiet, clock(silent * 1000));
        if (percent >= 0) t += "\n" + s(R.string.st_cpu, percent);
        if (b.restarts() > 0) t += "\n" + s(R.string.st_restarts, b.restarts());
        status.setText(t);
        status.setTextColor(idle && silent >= 60 || b.restarts() > 0 ? bad : dim);
        if (log.getVisibility() == VISIBLE) log.setText(TextUtils.join("\n", b.tail(14)));
    }
}
