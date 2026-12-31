package io.github.techguru4lyfe.tiramidroid;

import java.io.ByteArrayOutputStream;
import java.io.File;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.OutputStream;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;

/**
 * Google's ramdisk, untouched, with one more piece behind it. The kernel unpacks all pieces, later files win.
 * Android reads the build.prop in it before anything else.
 */
final class Ramdisk {
    private Ramdisk() {}

    static void build(File google, File out, String props) throws IOException {
        ByteArrayOutputStream c = new ByteArrayOutputStream();
        entry(c, 1, "system/etc/ramdisk/build.prop", 0100644, props.getBytes(StandardCharsets.UTF_8));
        entry(c, 2, "TRAILER!!!", 0, new byte[0]);
        byte[] d = c.toByteArray();
        // an LZ4 block that consists of plain text only
        ByteArrayOutputStream z = new ByteArrayOutputStream();
        z.write(0xf0);
        int rest = d.length - 15;
        for (; rest >= 255; rest -= 255) z.write(255);
        z.write(rest);
        z.write(d, 0, d.length);
        try (OutputStream o = new FileOutputStream(out)) {
            Files.copy(google.toPath(), o);
            int n = z.size();
            o.write(new byte[]{0x02, 0x21, 0x4c, 0x18, (byte) n, (byte) (n >> 8), (byte) (n >> 16), (byte) (n >> 24)});
            z.writeTo(o);
        }
    }

    private static void entry(ByteArrayOutputStream o, int ino, String name, int mode, byte[] d) {
        byte[] n = (name + "\0").getBytes(StandardCharsets.UTF_8);
        int[] f = {900000 + ino, mode, 0, 0, 1, 0, d.length, 0, 0, 0, 0, n.length, 0};
        StringBuilder h = new StringBuilder("070701");
        for (int v : f) h.append(String.format("%08X", v));
        byte[] hb = h.toString().getBytes(StandardCharsets.US_ASCII);
        o.write(hb, 0, hb.length);
        o.write(n, 0, n.length);
        while ((o.size() & 3) != 0) o.write(0);
        o.write(d, 0, d.length);
        while ((o.size() & 3) != 0) o.write(0);
    }
}
