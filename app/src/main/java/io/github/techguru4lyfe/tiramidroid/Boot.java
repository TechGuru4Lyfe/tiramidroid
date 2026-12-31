package io.github.techguru4lyfe.tiramidroid;

import java.util.ArrayDeque;
import java.util.ArrayList;
import java.util.List;
import java.util.regex.Matcher;
import java.util.regex.Pattern;

/**
 * Follows the guest's start by what the guest itself reports: the kernel's messages on the serial line and,
 * once its shell answers, Android's own start marks ("boot_progress_...") from its log.
 */
final class Boot {
    static final int KERNEL = 0, DISKS = 1, CODE = 2, CORE = 3, APPS = 4, SERVICES = 5, HOME = 6, DONE = 7;

    private static final Pattern LOG = Pattern.compile("^[VDIWEF]/(\\S+?)\\s*\\(\\s*\\d+\\): (.*)");
    private static final Pattern ZIP = Pattern.compile("--zip-location=(?:\\S*/)?([^/\\s]+?)(?:\\.apk|\\.jar)?(?:\\s|$)");
    private static final Pattern PROC = Pattern.compile("Start proc \\d+:([\\w.]+)");
    private static final Pattern SERVICE = Pattern.compile("Starting (?:\\w+\\.)+([\\w]+)");
    private static final int KEEP = 400;

    /** when each stage began, 0 = not reached or skipped */
    private final long[] began = new long[DONE + 1];
    private final ArrayDeque<String> lines = new ArrayDeque<>();
    private final StringBuilder serialRest = new StringBuilder(), shellRest = new StringBuilder();
    private int stage = -1, restarts, apps;
    private long lastSign;
    private String detail = "", lastApp = "";
    private boolean systemUp;

    synchronized void begin(long now) { lastSign = now; }

    synchronized int stage() { return stage; }
    synchronized long began(int s) { return began[s]; }
    /** when stage s ended: the start of the next one that was reached */
    synchronized long ended(int s) {
        for (int i = s + 1; i <= DONE; i++) if (began[i] != 0) return began[i];
        return 0;
    }
    synchronized long lastSign() { return lastSign; }
    synchronized String detail() { return detail; }
    /** Android's core died and was started again this many times */
    synchronized int restarts() { return restarts; }
    synchronized int apps() { return apps; }
    /** Android says that its start is complete, even if the home screen is not there yet */
    synchronized boolean systemUp() { return systemUp; }
    synchronized List<String> tail(int n) {
        List<String> l = new ArrayList<>(lines);
        return l.subList(Math.max(0, l.size() - n), l.size());
    }

    synchronized void serial(String s, long now) { feed(serialRest, s, now, true); }
    synchronized void shell(String s, long now) { feed(shellRest, s, now, false); }

    private void feed(StringBuilder rest, String s, long now, boolean kernel) {
        rest.append(s);
        for (int i; (i = rest.indexOf("\n")) >= 0; ) {
            String l = rest.substring(0, i).replace("\r", "");
            rest.delete(0, i + 1);
            if (l.trim().isEmpty()) continue;
            if (kernel) kernelLine(l, now); else shellLine(l, now);
        }
        if (rest.length() > 1 << 16) rest.setLength(0);
    }

    private void keep(String l, long now) {
        lastSign = now;
        lines.add(l.length() > 200 ? l.substring(0, 200) : l);
        if (lines.size() > KEEP) lines.remove();
    }

    private void reach(int s, long now) {
        if (s <= stage) return;
        stage = s;
        began[s] = now;
        detail = "";
    }

    private void kernelLine(String l, long now) {
        keep(l, now);
        reach(KERNEL, now);
        if (!l.contains("init: ")) return;
        if (l.contains("first stage started")) reach(DISKS, now);
        else if (l.contains("derive_classpath'")) reach(CODE, now);
        else if (l.contains("starting service 'zygote'")) reach(CORE, now);
    }

    private void shellLine(String l, long now) {
        if (l.startsWith("TIRA-")) {
            keep(l, now);
            if (l.startsWith("TIRA-UP")) { systemUp = true; reach(HOME, now); }
            else if (l.startsWith("TIRA-HOME")) { systemUp = true; reach(DONE, now); }
            return;
        }
        Matcher m = LOG.matcher(l);
        if (!m.matches()) return;       // echo of our own commands
        keep(l, now);
        String tag = m.group(1), msg = m.group(2);
        switch (tag) {
            case "boot_progress_start":
                if (began[CORE] != 0 && stage > CORE) { restarts++; stage = CORE; for (int i = CORE + 1; i <= DONE; i++) began[i] = 0; }
                reach(CORE, now);
                break;
            case "boot_progress_pms_start": reach(APPS, now); break;
            case "boot_progress_ams_ready": reach(SERVICES, now); break;
            case "boot_progress_enable_screen": reach(HOME, now); break;
            case "dex2oat64":
                Matcher z = ZIP.matcher(msg);
                if (stage == APPS && z.find()) {
                    detail = z.group(1);
                    if (!detail.equals(lastApp)) { apps++; lastApp = detail; }
                }
                break;
            case "SystemServiceManager":
                Matcher s = SERVICE.matcher(msg);
                if (stage != APPS && s.find()) detail = s.group(1);
                break;
            case "ActivityManager":
                Matcher p = PROC.matcher(msg);
                if (stage != APPS && p.find()) detail = p.group(1);
                break;
            default:
        }
    }

    /** For the guest's shell: report the start, then set what an emulated phone needs, then wait for the home screen. */
    static String script(int w, int h) {
        // no stty here: it would throw away the lines that are already waiting behind it
        return "exec 2>/dev/null\n"
                + "logcat -v brief -b events,main,system boot_progress_start:I boot_progress_preload_start:I\\\n"
                + " boot_progress_preload_end:I boot_progress_system_run:I boot_progress_pms_start:I\\\n"
                + " boot_progress_pms_system_scan_start:I boot_progress_pms_data_scan_start:I\\\n"
                + " boot_progress_pms_scan_end:I boot_progress_pms_ready:I boot_progress_ams_ready:I\\\n"
                + " boot_progress_enable_screen:I dex2oat64:I SystemServiceManager:I ActivityManager:I\\\n"
                + " AndroidRuntime:E DEBUG:F '*:S' </dev/null &\n"
                + "while [ \"$(getprop sys.boot_completed)\" != 1 ]; do sleep 1; done\n"
                + "echo TIRA\"\"-UP\n"
                // these talk to system services, which refuse this console as input or output
                + "(settings put system screen_off_timeout 1800000\n"
                + "settings put secure immersive_mode_confirmations confirmed\n"
                + "input keyevent 224\nsleep 10\n"
                // on a slow start the wallpaper is laid out before the screen's size is known; a change makes Android do it again
                + "wm size " + w + "x" + (h - 8) + "\nsleep 3\nwm size reset) </dev/null >/dev/null 2>&1\n"
                + "until dumpsys window </dev/null | grep -q 'mCurrentFocus.*launcher'; do sleep 2; done\n"
                + "echo TIRA\"\"-HOME\nsleep 5\nkill %1\n";
    }
}
