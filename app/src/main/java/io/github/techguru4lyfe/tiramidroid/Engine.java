package io.github.techguru4lyfe.tiramidroid;

import android.app.ActivityManager;
import android.content.Context;
import android.net.LocalSocket;
import android.net.LocalSocketAddress;
import java.io.File;
import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.util.ArrayList;
import java.util.List;
import java.util.Locale;
import java.util.TimeZone;
import java.util.concurrent.ExecutorService;
import java.util.concurrent.Executors;
import java.util.concurrent.TimeUnit;

/** Starts QEMU with the Android 13 board and talks to it by sockets. The picture comes from Gl. */
final class Engine {
    static final int KEY_VOLUME_DOWN = 114, KEY_VOLUME_UP = 115, KEY_POWER = 116, KEY_BACK = 158;
    /** positions on the guest's touch screen run from 0 to this */
    static final int TOUCH_MAX = 0x7fff;

    final int w, h, dpi;
    private final File work, images;
    private final ExecutorService out = Executors.newSingleThreadExecutor();
    private Process process;
    private OutputStream touchOut, controlOut;
    private volatile Sound sound;
    private volatile boolean stopped, paused;
    private boolean gl;
    volatile boolean started;

    Engine(Context c, int w, int h, int dpi) {
        this.w = w; this.h = h; this.dpi = dpi;
        images = imageDir(c);
        work = dataDir(c);
    }

    static File imageDir(Context c) { return new File(c.getFilesDir(), "android-33"); }
    static File dataDir(Context c) { return new File(c.getFilesDir(), "phone"); }

    void start(Context c) throws IOException, InterruptedException {
        work.mkdirs();
        File data = new File(work, "data.img"), meta = new File(work, "meta.img"), rd = new File(work, "ramdisk.img");
        File gs = new File(work, "g.sock"), ts = new File(work, "t.sock"), cs = new File(work, "c.sock"), ls = new File(work, "l.sock"), hs = new File(work, "h.sock");
        if (!new File(work, "made").exists()) {
            Installer.emptyDisk(c.getAssets().open("empty-data.bin"), data);
            meta.delete();
            Files.copy(new File(images, "encryptionkey.img").toPath(), meta.toPath());
            new File(work, "made").createNewFile();
        }
        String zone = TimeZone.getDefault().getID();
        Ramdisk.build(new File(images, "ramdisk.img"), rd,
                // everything takes longer on an emulated processor: be patient before calling an app stuck
                "ro.hw_timeout_multiplier=12\nro.sf.lcd_density=" + dpi + "\nqemu.hw.mainkeys=0\n"
                        + "ro.lockscreen.disable.default=1\npersist.sys.timezone=" + zone
                        + "\npersist.sys.locale=" + Locale.getDefault().toLanguageTag() + "\n");
        for (File f : new File[]{gs, ts, cs, ls, hs}) f.delete();
        if (!Gl.start(gs.getPath(), w, h, dpi, 60)) throw new IOException(c.getString(R.string.no_gl));
        gl = true;

        ActivityManager.MemoryInfo mi = new ActivityManager.MemoryInfo();
        c.getSystemService(ActivityManager.class).getMemoryInfo(mi);
        long mem = Math.max(2560, Math.min(4096, (mi.totalMem >> 20) / 3));
        int cpus = Math.max(2, Math.min(6, Runtime.getRuntime().availableProcessors() - 2));
        List<String> a = new ArrayList<>(List.of(c.getApplicationInfo().nativeLibraryDir + "/libqemu.so",
                "-M", "virt,android=on,gic-version=3", "-cpu", "cortex-a76", "-smp", String.valueOf(cpus), "-m", String.valueOf(mem),
                "-accel", "tcg,thread=multi,tb-size=512", "-nodefaults", "-no-reboot", "-display", "none",
                "-global", "virtio-mmio.force-legacy=false",
                "-global", "tira-pipe.renderer=" + gs, "-global", "tira-pipe.props=qemu.timezone=" + zone,
                "-global", "tira-pipe.touch=touch", "-chardev", "socket,id=touch,server=on,wait=off,path=" + ts,
                "-global", "tira-pipe.link=link", "-chardev", "socket,id=link,server=on,wait=off,path=" + ls,
                "-chardev", "socket,id=ctl,server=on,wait=off,path=" + cs, "-mon", "chardev=ctl,mode=readline",
                "-serial", "file:" + new File(work, "boot.log"), "-chardev", "socket,id=shell,server=on,wait=off,path=" + hs,
                "-kernel", new File(images, "kernel-ranchu").getPath(), "-initrd", rd.getPath(),
                "-append", "console=ttyAMA0,38400 quiet audit=0 psi=1 loop.max_part=7 androidboot.hardware=ranchu androidboot.qemu=1"
                        + " androidboot.boot_devices=a003a00.virtio_mmio androidboot.hardwareegl=emulation"
                        + " androidboot.qemu.gltransport.name=pipe androidboot.debug.hwui.renderer=skiagl"
                        + " androidboot.opengles.version=196608 androidboot.lcd_density=" + dpi
                        + " androidboot.debug.sf.nobootanimation=1 androidboot.console=hvc0 androidboot.serialno=TIRA13 androidboot.logcat=*:S"));
        // Android finds its disks by their place on the board, so these three come first and in this order
        disk(a, "data", data, "");
        disk(a, "meta", meta, "");
        disk(a, "sys", new File(images, "system.img"), ",read-only=on");
        for (String d : new String[]{"goldfish-address-space", "virtio-sound-pci,audiodev=snd,streams=2", "virtio-multitouch-device",
                "virtio-keyboard-device", "virtio-net-device,netdev=pxnet,mac=52:54:00:12:34:56",
                // Google's image keeps the first network card for itself, the second one becomes ordinary internet
                "virtio-net-device,mac=52:54:00:12:34:57", "virtio-rng-device", "virtio-serial-device", "virtconsole,chardev=shell"}) {
            a.add("-device");
            a.add(d);
        }
        a.add("-audiodev");
        a.add("none,id=snd,out.frequency=44100,out.channels=2,out.format=s16");

        ProcessBuilder b = new ProcessBuilder(a).redirectErrorStream(true).redirectOutput(new File(work, "engine.log"));
        b.environment().put("TMPDIR", c.getCacheDir().getPath());
        process = b.start();
        touchOut = connect(ts).getOutputStream();
        LocalSocket control = connect(cs);
        controlOut = control.getOutputStream();
        InputStream drain = control.getInputStream();
        Thread t = new Thread(() -> { byte[] x = new byte[4096]; try { while (drain.read(x) > 0) { } } catch (IOException ignored) { } }, "monitor");
        t.setDaemon(true);
        t.start();
        sound = new Sound(connect(ls));
        LocalSocket shell = connect(hs);
        Thread f = new Thread(() -> finish(shell), "shell");
        f.setDaemon(true);
        f.start();
        started = true;
        if (stopped) stop(); else if (paused) { sound.pause(true); command("stop"); }
    }

    /** Once Android is up, its own shell sets what an emulated phone needs. */
    private void finish(LocalSocket shell) {
        String cmd = "while [ \"$(getprop sys.boot_completed)\" != 1 ]; do sleep 2; done\n"
                // these talk to system services, which refuse this console as input or output
                + "(settings put system screen_off_timeout 1800000\n"
                + "settings put secure immersive_mode_confirmations confirmed\n"
                + "input keyevent 224\nsleep 15\n"
                // on a slow start the wallpaper is laid out before the screen's size is known; a change makes Android do it again
                + "wm size " + w + "x" + (h - 8) + "\nsleep 3\nwm size reset) </dev/null >/dev/null 2>&1\n";
        try {
            InputStream in = shell.getInputStream();
            byte[] b = new byte[4096];
            StringBuilder seen = new StringBuilder();
            for (int n; seen.indexOf("$ ") < 0; ) {
                if ((n = in.read(b)) < 0) return;
                seen.append(new String(b, 0, n, StandardCharsets.ISO_8859_1));
            }
            byte[] c = cmd.getBytes(StandardCharsets.US_ASCII);
            for (int i = 0; i < c.length; i += 32) { shell.getOutputStream().write(c, i, Math.min(32, c.length - i)); Thread.sleep(50); }
            while (in.read(b) >= 0) { }
        } catch (IOException | InterruptedException ignored) { }
    }

    private static void disk(List<String> a, String id, File f, String more) {
        a.add("-drive");
        a.add("if=none,format=raw,id=" + id + ",file=" + f + more);
        a.add("-device");
        a.add("virtio-blk-device,drive=" + id);
    }

    private LocalSocket connect(File f) throws IOException, InterruptedException {
        for (int i = 0; ; i++) {
            if (!process.isAlive()) throw new IOException(log());
            LocalSocket s = new LocalSocket();
            try { s.connect(new LocalSocketAddress(f.getPath(), LocalSocketAddress.Namespace.FILESYSTEM)); return s; }
            catch (IOException e) { s.close(); if (i > 100) throw e; Thread.sleep(100); }
        }
    }

    /** The end of the engine's own messages, for error dialogs. */
    String log() {
        try {
            String s = new String(Files.readAllBytes(new File(work, "engine.log").toPath()), StandardCharsets.UTF_8).trim();
            return s.isEmpty() ? "engine stopped" : s.substring(Math.max(0, s.length() - 400));
        } catch (IOException e) { return "engine stopped"; }
    }

    boolean alive() { return process != null && process.isAlive(); }

    /* touch packets: kind, slot, a (16 bit), b (16 bit), 2 spare bytes */
    void down(int slot, int x, int y) { packet(1, slot, x, y); }
    void move(int slot, int x, int y) { packet(2, slot, x, y); }
    void up(int slot) { packet(3, slot, 0, 0); }
    void key(int code, boolean down) { packet(4, 0, code, down ? 1 : 0); }
    void sync() { packet(5, 0, 0, 0); }

    private void packet(int kind, int slot, int a, int b) {
        byte[] p = {(byte) kind, (byte) slot, (byte) a, (byte) (a >> 8), (byte) b, (byte) (b >> 8), 0, 0};
        send(() -> { if (touchOut != null) touchOut.write(p); });
    }

    private interface Io { void run() throws IOException; }

    private void send(Io io) {
        if (!out.isShutdown()) out.execute(() -> { try { io.run(); } catch (IOException ignored) { } });
    }

    private void command(String s) {
        send(() -> { if (controlOut != null) { controlOut.write((s + "\n").getBytes(StandardCharsets.US_ASCII)); controlOut.flush(); } });
    }

    /** A paused guest uses no processor time, so Android leaves it alone while the app is in the background. */
    void pause(boolean p) {
        if (paused == p) return;
        paused = p;
        Sound s = sound;
        if (s != null) s.pause(p);
        if (started) command(p ? "stop" : "cont");
    }

    void stop() {
        stopped = true;
        Sound s = sound;
        if (s != null) s.close();
        command("quit");
        Process p = process;
        out.shutdown();
        new Thread(() -> {
            try {
                if (p != null && !p.waitFor(5, TimeUnit.SECONDS)) p.destroyForcibly().waitFor();
            } catch (InterruptedException ignored) { }
            if (gl) Gl.stop();
            gl = false;
        }, "stop").start();
    }
}
