#!/bin/bash
# Builds app/src/main/jniLibs/arm64-v8a/libtiragl.so: renderer.cpp and Google's gfxstream decoders (Apache 2.0).
# Needs git and ANDROID_NDK (r28c).
set -euo pipefail
cd "$(dirname "$0")"; g=work/gfxstream; rev=f2a035a1d2cbc05f77c235b4ea6654f0c2610ae5
if [ ! -d $g ]; then
  mkdir -p $g; git -C $g init -q; git -C $g fetch -q --depth 1 https://github.com/google/gfxstream $rev; git -C $g checkout -q FETCH_HEAD
fi
cxx=$ANDROID_NDK/toolchains/llvm/prebuilt/linux-x86_64/bin/aarch64-linux-android29-clang++
inc="-I. -I$g/include"
for d in gl/gles2_dec gl/gles1_dec renderControl_dec gl gl/glsnapshot gl/OpenGLESDispatch/include decoder_common/include iostream/include include common/include library/include; do inc="$inc -I$g/host/$d"; done
for d in base logging; do inc="$inc -I$g/common/$d/include"; done
src="renderer.cpp jni.cpp stubs.cpp $g/common/logging/logging.cpp"
for f in gl/gles2_dec/gles2_dec gl/gles2_dec/gles2_server_context gl/gles2_dec/gles_v2_decoder gl/gles1_dec/gles1_dec gl/gles1_dec/gles1_server_context \
         gl/gles1_dec/gles_v1_decoder renderControl_dec/renderControl_dec renderControl_dec/renderControl_server_context \
         decoder_common/ChecksumCalculator decoder_common/ChecksumCalculatorThreadInfo decoder_common/glUtils; do src="$src $g/host/$f.cpp"; done
mkdir -p work/o; for s in $src; do echo "$s"; done | xargs -P "$(nproc)" -I{} sh -c "$cxx -std=c++20 -O2 -fPIC -w -fvisibility=hidden $inc -c {} -o work/o/\$(basename {}).o"
o=../app/src/main/jniLibs/arm64-v8a; mkdir -p $o
$cxx -shared -s -static-libstdc++ -Wl,-z,max-page-size=16384 -Wl,--no-undefined -Wl,-soname,libtiragl.so work/o/*.o -o $o/libtiragl.so -lEGL -lGLESv3 -landroid -llog -ldl
ls -la $o
