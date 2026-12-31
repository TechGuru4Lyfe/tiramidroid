package io.github.techguru4lyfe.tiramidroid;

import android.media.AudioAttributes;
import android.media.AudioFormat;
import android.media.AudioTrack;
import android.net.LocalSocket;
import java.io.DataInputStream;
import java.io.IOException;

/** Plays what the guest's sound card gets: 44100 Hz stereo. Messages: u32 type (1 = sound), u32 length, data. */
final class Sound {
    private final LocalSocket socket;
    private AudioTrack track;
    private long lastPcm;
    private boolean paused, closed;

    Sound(LocalSocket s) {
        socket = s;
        Thread t = new Thread(this::read, "sound");
        t.setDaemon(true);
        t.start();
    }

    private void read() {
        try {
            DataInputStream in = new DataInputStream(socket.getInputStream());
            byte[] d = new byte[1 << 16];
            for (;;) {
                int type = Integer.reverseBytes(in.readInt()), n = Integer.reverseBytes(in.readInt());
                if (n < 0 || n > 1 << 24) return;
                if (n > d.length) d = new byte[n];
                in.readFully(d, 0, n);
                if (type == 1) play(d, n);
            }
        } catch (IOException ignored) { }
    }

    /** Never blocks: what does not fit is dropped, or the engine would have to wait. */
    private synchronized void play(byte[] d, int n) {
        if (paused || closed) return;
        boolean silent = true;
        for (int i = 0; i < n; i++) if (d[i] != 0) { silent = false; break; }
        if (track == null) {
            if (silent) return;
            int min = AudioTrack.getMinBufferSize(44100, AudioFormat.CHANNEL_OUT_STEREO, AudioFormat.ENCODING_PCM_16BIT);
            track = new AudioTrack.Builder()
                    .setAudioAttributes(new AudioAttributes.Builder().setUsage(AudioAttributes.USAGE_MEDIA).build())
                    .setAudioFormat(new AudioFormat.Builder().setSampleRate(44100).setChannelMask(AudioFormat.CHANNEL_OUT_STEREO).setEncoding(AudioFormat.ENCODING_PCM_16BIT).build())
                    .setBufferSizeInBytes(Math.max(min, 176400 / 5)).build();
            if (track.getState() != AudioTrack.STATE_INITIALIZED) { track.release(); track = null; return; }
        }
        long now = System.nanoTime();
        if (now - lastPcm > 300_000_000L) {
            // a new sound: begin with a tenth of a second of silence as a cushion against stutter
            track.pause();
            track.flush();
            track.write(new byte[17640], 0, 17640, AudioTrack.WRITE_NON_BLOCKING);
            track.play();
        }
        lastPcm = now;
        track.write(d, 0, n & ~3, AudioTrack.WRITE_NON_BLOCKING);
    }

    synchronized void pause(boolean p) {
        paused = p;
        if (p && track != null) { track.pause(); track.flush(); lastPcm = 0; }
    }

    synchronized void close() {
        closed = true;
        if (track != null) track.release();
        track = null;
        try { socket.close(); } catch (IOException ignored) { }
    }
}
