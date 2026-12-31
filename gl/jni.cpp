// SPDX-License-Identifier: Apache-2.0
#include <android/native_window_jni.h>
#include <jni.h>
#include "renderer.h"

#define F(type, name) extern "C" JNIEXPORT type JNICALL Java_io_github_techguru4lyfe_tiramidroid_Gl_##name

F(jboolean, start)(JNIEnv* e, jclass, jstring path, jint w, jint h, jint dpi, jint fps) {
    const char* p = e->GetStringUTFChars(path, nullptr);
    bool ok = tira_start(p, w, h, dpi, fps);
    e->ReleaseStringUTFChars(path, p);
    return ok;
}

F(void, window)(JNIEnv* e, jclass, jobject surface) {
    static ANativeWindow* old;
    ANativeWindow* w = surface ? ANativeWindow_fromSurface(e, surface) : nullptr;
    tira_window(w);
    if (old) ANativeWindow_release(old);
    old = w;
}

F(jint, frames)(JNIEnv*, jclass) { return (jint)tira_frames(); }
F(void, stop)(JNIEnv*, jclass) { tira_stop(); }
