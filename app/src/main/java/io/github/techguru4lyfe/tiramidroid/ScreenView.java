package io.github.techguru4lyfe.tiramidroid;

import android.annotation.SuppressLint;
import android.content.Context;
import android.view.MotionEvent;
import android.view.SurfaceHolder;
import android.view.SurfaceView;

/** The guest's screen: Gl draws into this surface, fingers become guest touches. */
@SuppressLint("ViewConstructor")
final class ScreenView extends SurfaceView implements SurfaceHolder.Callback {
    private final Engine engine;

    ScreenView(Context c, Engine e) {
        super(c);
        engine = e;
        getHolder().setFixedSize(e.w, e.h);
        getHolder().addCallback(this);
    }

    /** As large as fits, always in the guest's proportions. */
    @Override protected void onMeasure(int ws, int hs) {
        int w = MeasureSpec.getSize(ws), h = MeasureSpec.getSize(hs);
        if ((long) w * engine.h > (long) h * engine.w) w = (int) ((long) h * engine.w / engine.h);
        else h = (int) ((long) w * engine.h / engine.w);
        setMeasuredDimension(w, h);
    }

    @Override public void surfaceCreated(SurfaceHolder h) { }
    @Override public void surfaceChanged(SurfaceHolder h, int f, int w, int hh) { Gl.window(h.getSurface()); }
    @Override public void surfaceDestroyed(SurfaceHolder h) { Gl.window(null); }

    private static int to(float v, int size) { return Math.max(0, Math.min(Engine.TOUCH_MAX, Math.round(v * Engine.TOUCH_MAX / Math.max(1, size)))); }

    @SuppressLint("ClickableViewAccessibility")
    @Override public boolean onTouchEvent(MotionEvent e) {
        int i = e.getActionIndex(), id = e.getPointerId(i);
        switch (e.getActionMasked()) {
            case MotionEvent.ACTION_DOWN:
            case MotionEvent.ACTION_POINTER_DOWN:
                if (id < 10) engine.down(id, to(e.getX(i), getWidth()), to(e.getY(i), getHeight()));
                break;
            case MotionEvent.ACTION_MOVE:
                for (int k = 0; k < e.getPointerCount(); k++)
                    if (e.getPointerId(k) < 10) engine.move(e.getPointerId(k), to(e.getX(k), getWidth()), to(e.getY(k), getHeight()));
                break;
            case MotionEvent.ACTION_UP:
            case MotionEvent.ACTION_POINTER_UP:
                if (id < 10) engine.up(id);
                break;
            case MotionEvent.ACTION_CANCEL:
                for (int k = 0; k < 10; k++) engine.up(k);
                break;
            default: return true;
        }
        engine.sync();
        return true;
    }
}
