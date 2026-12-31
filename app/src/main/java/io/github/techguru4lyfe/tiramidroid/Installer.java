package io.github.techguru4lyfe.tiramidroid;

import java.io.BufferedInputStream;
import java.io.DataInputStream;
import java.io.EOFException;
import java.io.File;
import java.io.FileInputStream;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import java.io.RandomAccessFile;
import java.net.HttpURLConnection;
import java.net.URL;
import java.nio.charset.StandardCharsets;
import java.security.MessageDigest;
import java.util.Arrays;
import java.util.zip.GZIPInputStream;
import java.util.zip.ZipEntry;
import java.util.zip.ZipInputStream;

/** Downloads Google's Android 13 emulator image, checks it, unpacks it and adjusts four spots in it. */
final class Installer {
    /** stage 0 = download, 1 = check, 2 = unpack */
    interface Progress { void at(int stage, int percent); }

    private static final String URL = "https://dl.google.com/android/repository/sys-img/android/arm64-v8a-33_r02.zip";
    private static final String SHA256 = "55ba9a20d473dd5351c77342016956342c40375f3e073b65a43dc9db13ccc5c6";
    static final long SIZE = 672331372L;
    /** the zip, the unpacked files and some room for apps */
    static final long NEEDED = 6L << 30;
    private static final String[] FILES = {"system.img", "ramdisk.img", "kernel-ranchu", "encryptionkey.img"};

    /* The image is pinned by its checksum, so these places are always the same. Every change keeps its length. */
    private static final Object[][] CHANGES = {
        // data encryption: slow on an emulated processor, and Android already protects the app's files
        {0x4d0012faL, "fileencryption=aes-256-xts:aes-256-cts,reservedsize=128M,fsverity,keydirectory=/metadata/vold/metadata_encryption,latemount",
                "reservedsize=128M,fsverity,latemount"},
        // there is no Bluetooth chip; Android would start its service again and again
        {0x4d03d2f7L, "<feature name=\"android.hardware.bluetooth\" />", ""},
        {0x4d0536a3L, "<feature name=\"android.hardware.bluetooth\" />", ""},
        // but there is a wired network
        {0x4d03e2feL, "<feature name=\"android.hardware.bluetooth_le\" />", "<feature name=\"android.hardware.ethernet\" />"},
    };

    private Installer() {}

    static boolean ready(File dir) { return new File(dir, "done").exists(); }

    static void install(File dir, Progress p) throws Exception {
        dir.mkdirs();
        File zip = new File(dir, "image.zip");
        for (int attempt = 0; ; attempt++) {
            try { download(zip, p); break; } catch (IOException e) { if (attempt == 4) throw e; Thread.sleep(2000); }
        }
        MessageDigest md = MessageDigest.getInstance("SHA-256");
        byte[] buf = new byte[1 << 18];
        long seen = 0;
        try (InputStream in = new FileInputStream(zip)) {
            for (int n; (n = in.read(buf)) > 0; ) { md.update(buf, 0, n); seen += n; p.at(1, (int) (seen * 100 / SIZE)); }
        }
        StringBuilder hex = new StringBuilder();
        for (byte b : md.digest()) hex.append(String.format("%02x", b & 255));
        if (!hex.toString().equals(SHA256)) { zip.delete(); throw new IOException("SHA-256 mismatch"); }
        long[] in = {0};
        try (ZipInputStream z = new ZipInputStream(new BufferedInputStream(new FileInputStream(zip) {
            @Override public int read(byte[] b, int o, int l) throws IOException { int n = super.read(b, o, l); if (n > 0) in[0] += n; return n; }
        }, 1 << 18))) {
            for (ZipEntry e; (e = z.getNextEntry()) != null; ) {
                String name = e.getName().substring(e.getName().lastIndexOf('/') + 1);
                if (Arrays.asList(FILES).contains(name)) sparse(z, new File(dir, name), () -> p.at(2, (int) (in[0] * 100 / SIZE)));
            }
        }
        for (String f : FILES) if (!new File(dir, f).exists()) throw new IOException(f + " missing");
        adjust(new File(dir, "system.img"));
        new File(dir, "done").createNewFile();
        zip.delete();
    }

    private static void adjust(File image) throws IOException {
        try (RandomAccessFile f = new RandomAccessFile(image, "rw")) {
            for (Object[] c : CHANGES) {
                byte[] old = ((String) c[1]).getBytes(StandardCharsets.US_ASCII), now = new byte[old.length], is = new byte[old.length];
                Arrays.fill(now, (byte) ' ');
                byte[] t = ((String) c[2]).getBytes(StandardCharsets.US_ASCII);
                System.arraycopy(t, 0, now, 0, t.length);
                f.seek((Long) c[0]);
                f.readFully(is);
                if (!Arrays.equals(is, old)) throw new IOException("unexpected image");
                f.seek((Long) c[0]);
                f.write(now);
            }
        }
    }

    /** Disk images are mostly empty: skip zero blocks so they take no space. */
    private static void sparse(InputStream in, File out, Runnable tick) throws IOException {
        out.delete();
        byte[] b = new byte[1 << 16];
        long pos = 0;
        try (RandomAccessFile f = new RandomAccessFile(out, "rw")) {
            for (int blocks = 0; ; blocks++) {
                int n = 0;
                for (int r; n < b.length && (r = in.read(b, n, b.length - n)) > 0; ) n += r;
                if (n == 0) break;
                boolean zero = true;
                for (int i = 0; i < n; i++) if (b[i] != 0) { zero = false; break; }
                if (!zero) { f.seek(pos); f.write(b, 0, n); }
                pos += n;
                if ((blocks & 255) == 0) tick.run();
                if (n < b.length) break;
            }
            f.setLength(pos);
        }
    }

    /** An empty disk: its length, then only the blocks that are not empty, each with its number. */
    static void emptyDisk(InputStream asset, File out) throws IOException {
        out.delete();
        byte[] b = new byte[4096];
        try (DataInputStream d = new DataInputStream(new BufferedInputStream(new GZIPInputStream(asset), 1 << 16));
             RandomAccessFile f = new RandomAccessFile(out, "rw")) {
            f.setLength(d.readLong());
            for (;;) {
                int block;
                try { block = d.readInt(); } catch (EOFException e) { break; }
                d.readFully(b);
                f.seek(block * 4096L);
                f.write(b);
            }
        }
    }

    private static void download(File zip, Progress p) throws IOException {
        long have = zip.length();
        if (have == SIZE) return;
        if (have > SIZE) { zip.delete(); have = 0; }
        HttpURLConnection c = (HttpURLConnection) new URL(URL).openConnection();
        c.setConnectTimeout(20000);
        c.setReadTimeout(30000);
        if (have > 0) c.setRequestProperty("Range", "bytes=" + have + "-");
        int code = c.getResponseCode();
        if (code != 200 && code != 206) throw new IOException("HTTP " + code);
        if (code == 200) have = 0;
        byte[] buf = new byte[1 << 17];
        try (InputStream in = c.getInputStream(); OutputStream o = new FileOutputStream(zip, have > 0)) {
            for (int n; (n = in.read(buf)) > 0; ) { o.write(buf, 0, n); have += n; p.at(0, (int) (have * 100 / SIZE)); }
        }
        if (have != SIZE) throw new IOException("incomplete download");
    }
}
