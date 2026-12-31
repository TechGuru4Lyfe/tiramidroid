package io.github.techguru4lyfe.tiramidroid;

import android.view.Surface;

/** The guest's OpenGL ES, run by this phone's own driver (gl/renderer.cpp). */
final class Gl {
    static { System.loadLibrary("tiragl"); }

    private Gl() {}

    /** False when this phone's driver cannot do it. */
    static native boolean start(String socket, int w, int h, int dpi, int fps);
    /** null takes the picture away; returns once the old surface is no longer in use. */
    static native void window(Surface s);
    static native int frames();
    static native void stop();
}
