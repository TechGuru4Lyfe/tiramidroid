# tiramidroid

**Early test version.** Android 13 "Tiramisu", the Android of the iOS 16 days (2022/23), inside an ordinary Android app. No root, no flashing.

The app was tested on emulators only, not on a phone yet.

## How it works
- **Engine:** QEMU 11.1.0 with a small patch (`engine/`) runs Google's official Android 13 emulator image on a virtual ARM64 board. Every instruction is translated, so it is slow: expect several minutes for the first start.
- **Graphics:** Android 13 needs real OpenGL ES. The guest packs its GL calls into a stream; `gl/renderer.cpp` unpacks them with the decoders of Google's [gfxstream](https://github.com/google/gfxstream) and makes them again with this phone's own graphics driver. This runs in the app itself, apart from the engine.

## Start-up page
The start is long, so the app shows seven real stages with their times. They come from the kernel's messages and from Android's own `boot_progress` marks, read through the guest's console (`Boot.java`), not from a guess. The page also tells how long ago the last message came and how busy the engine is, so a slow start and a stuck one look different. **Share log** sends all of it as text.

## What works
Tested on emulators: home screen, app list, settings, notification shade, touch, wallpaper, shared graphics driver, unpacking of the system files.

Built in but not tested yet: internet through the phone's connection (the guest gets its address and reaches the gateway), sound output, on-screen keyboard, the volume and power buttons.

## What does not
- No Google Play: this is the plain Android (AOSP) image.
- No camera, microphone, Bluetooth, Wi-Fi, calls or SMS.
- OpenGL ES 3.0 at most, no Vulkan. Only 64-bit apps.
- Notification sounds may be missing: the guest's reader for OGG files crashes.

## System files
Not included. The app downloads them once from `dl.google.com` (641 MB) and checks the SHA-256. Google's Android SDK license applies to them; do not pass them on. After unpacking, the app changes four short texts in its own copy: data encryption off, Bluetooth off, Ethernet on (`Installer.java`).

Needs Android 10 or newer on a 64-bit ARM phone with OpenGL ES 3.0, 6 GB of free space and preferably 8 GB of memory or more.

## Build
```
export ANDROID_NDK=/path/to/ndk   # r28c
engine/build.sh                   # libqemu.so
gl/build.sh                       # libtiragl.so
echo "sdk.dir=/path/to/sdk" > local.properties
./gradlew assembleRelease
```
Without your own key the APK is signed with the debug key: fine for testing, not for publishing.

`gl/testmain.cpp` runs the renderer on a PC without a window, for development.

## Release
`./publish.sh` creates the repository and a signing key, then pushes the tag. GitHub Actions builds the engine and the signed APK from this source and puts them in a release.

## Licenses
- `libqemu.so` is QEMU, GPL-2.0, and statically links glib (LGPL-2.1), libffi (MIT), PCRE2 (BSD) and proxy-libintl (LGPL-2.0). The app starts it as a separate program and talks to it over sockets.
- `libtiragl.so`: `gl/` and the gfxstream decoders, Apache 2.0.
- The license texts are inside the APK (`assets/licenses`), and every release carries the full engine source next to the APK.

The code was written with Claude (AI). Not connected to Google or Apple.
