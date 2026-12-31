#!/bin/bash
# Builds app/src/main/jniLibs/arm64-v8a/libqemu.so (QEMU 11.1.0 + our board, GPL-2.0) on Linux.
# Needs: git, gcc, python3, ninja, cmake, autoconf, automake, libtool, pkg-config and ANDROID_NDK (r28c).
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd); w=$here/work; p=$w/pfx; mkdir -p "$p/lib/pkgconfig" "$p/include"
t=$ANDROID_NDK/toolchains/llvm/prebuilt/linux-x86_64; export PATH=$t/bin:$PATH; cc=aarch64-linux-android28-clang
get() { [ -d "$w/$2" ] || git clone -q --depth 1 ${3:+-b "$3"} "https://github.com/$1" "$w/$2"; }
get qemu/qemu qemu v11.1.0; get GNOME/glib glib 2.80.0; get PCRE2Project/pcre2 pcre2 pcre2-10.44; get libffi/libffi libffi v3.4.6
get frida/proxy-libintl glib/subprojects/proxy-libintl; git -C "$w/glib/subprojects/proxy-libintl" fetch -q --depth 1 origin 33934de09af6a6627eb44e310a8079df009abdbb; git -C "$w/glib/subprojects/proxy-libintl" checkout -q 33934de09af6a6627eb44e310a8079df009abdbb
cd "$w/qemu"
[ -f hw/misc/tira.c ] || git apply "$here/qemu-11.1.0-tiramidroid.patch"
for s in "dgibson/dtc dtc" "qemu/keycodemapdb keycodemapdb"; do
  set -- $s; [ -d "subprojects/$2" ] || { git clone -q "https://github.com/$1" "subprojects/$2"; git -C "subprojects/$2" checkout -q "$(sed -n 's/^revision *= *//p' "subprojects/$2.wrap")"; }
done
[ -x "$w/venv/bin/meson" ] || { python3 -m venv "$w/venv"; "$w/venv/bin/pip" install -q meson packaging; }
cat > "$w/cross.ini" <<X
[binaries]
c = '$cc'
cpp = 'aarch64-linux-android28-clang++'
ar = 'llvm-ar'
strip = 'llvm-strip'
pkg-config = 'pkg-config'
[built-in options]
c_args = ['-I$p/include','-O2']
c_link_args = ['-L$p/lib','-Wl,-z,max-page-size=16384']
[properties]
pkg_config_libdir = '$p/lib/pkgconfig'
[host_machine]
system = 'android'
cpu_family = 'aarch64'
cpu = 'aarch64'
endian = 'little'
X
cd "$w/libffi"; sed -i 's/^LT_SYS_SYMBOL_USCORE/sys_symbol_underscore=no/' configure.ac; autoreconf -fi
./configure --host=aarch64-linux-android CC=$cc AR=llvm-ar RANLIB=llvm-ranlib --prefix="$p" --disable-shared --with-pic --disable-docs --disable-multi-os-directory
make -j"$(nproc)" install
cmake -S "$w/pcre2" -B "$w/pcre2/b" -G Ninja -DCMAKE_TOOLCHAIN_FILE="$ANDROID_NDK/build/cmake/android.toolchain.cmake" -DANDROID_ABI=arm64-v8a -DANDROID_PLATFORM=28 \
  -DCMAKE_BUILD_TYPE=Release -DCMAKE_INSTALL_PREFIX="$p" -DBUILD_SHARED_LIBS=OFF -DPCRE2_BUILD_TESTS=OFF -DPCRE2_BUILD_PCRE2GREP=OFF
ninja -C "$w/pcre2/b" install
cd "$w/glib"; rm -rf b
"$w/venv/bin/meson" setup b --cross-file "$w/cross.ini" --prefix "$p" --default-library static --wrap-mode=nodownload -Dtests=false -Dintrospection=disabled -Dnls=disabled \
  -Dselinux=disabled -Dlibmount=disabled -Dxattr=false -Dlibelf=disabled -Dman-pages=disabled -Dglib_debug=disabled
ninja -C b install
printf 'Name: zlib\nDescription: NDK zlib\nVersion: 1.3\nLibs: -lz\n' > "$p/lib/pkgconfig/zlib.pc"
for l in rt util pthread; do llvm-ar rcs "$p/lib/lib$l.a"; done   # these are part of Android's libc
rm -rf "$w/build"; mkdir "$w/build"; cd "$w/build"
export PKG_CONFIG=$(command -v pkg-config) PKG_CONFIG_LIBDIR=$p/lib/pkgconfig
../qemu/configure --cross-prefix=llvm- --cc=$cc --cxx=aarch64-linux-android28-clang++ --host-cc=gcc --cpu=aarch64 --target-list=aarch64-softmmu --without-default-features \
  --enable-tcg --disable-pixman --disable-docs --disable-werror --disable-tools --disable-guest-agent --disable-rust --disable-stack-protector \
  --extra-cflags="-I$p/include -O2 -D_GNU_SOURCE" --extra-ldflags="-L$p/lib -Wl,-z,max-page-size=16384"
ninja qemu-system-aarch64
o=$here/../app/src/main/jniLibs/arm64-v8a; mkdir -p "$o"; llvm-strip -o "$o/libqemu.so" qemu-system-aarch64; ls -la "$o"
