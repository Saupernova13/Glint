# Glint for Android (arm64)

The Windows viewer's core pipeline, ported to Android: connect to the Glint
payload on port 7231 and watch, with sound, at 1080p60. Same Dear ImGui UI,
same latency modes, same settings files. This first release is the **core
viewer**: recording, screenshots, the gallery, the built-in player and the
picture-enhancement passes are not part of it (the tabs and buttons for them
are hidden), and URL entry uses the platform dialog because ImGui has no
Android soft-keyboard backend.

The upstream repository (MiladRTX/Glint) was archived on 2026-11-30 with no
stated reason. This port lives on a branch in a local fork.

## What it reuses and what it replaces

| Piece | Windows | Android |
|---|---|---|
| HTTP client | curl | same (curl built for arm64, HTTP only) |
| Session, pacing, threads | app.cpp | same, with a condition variable in place of the Win32 event + waitable timer |
| H.264 decode | FFmpeg + D3D11VA | MediaCodec (`AMediaCodec`), hardware by default, `c2.android.avc.decoder` as the CPU fallback |
| Colour conversion | Vulkan compute shader | same shader, same code |
| Sound | SDL2 | AAudio (low-latency shared stream) |
| Window and input | GLFW + mouse | native_app_glue + touch (first finger = click, second = pan, pinch = wheel); Back closes Settings, hides the controls while streaming, otherwise leaves |
| Settings, log | `%LOCALAPPDATA%\Glint` | app-private `files/Glint` (same conf format) |

No FFmpeg on Android: the payload sends raw PCM audio and the video decoder is
the platform's own. `media_stub.cpp` stands in for media.cpp, recorder.cpp and
player.cpp so the shared headers and UI code compile unchanged.

## Building

Prerequisites: Android SDK with the NDK, SDK CMake, build-tools and a JDK.

```
sdkmanager "ndk;29.0.14206865" "cmake;3.22.1" "build-tools;34.0.0" "platforms;android-35"
powershell -File app/android/build_android.ps1
```

The script builds curl for arm64 from the source pinned in
`app/build_deps.sh` (downloaded to `app/deps/src/` on first use), compiles the
native library with ndk-build (every run; it rebuilds only what changed),
dexes `GlintActivity.java` when it changed, compiles the launcher icon and
theme in `res/`, and produces `app/build/android/Glint-android.apk`, signed
with a local debug key (`~/.android/debug.keystore`, created on first run).
`-RebuildDeps` rebuilds curl, `-RebuildNative` rebuilds all native code and
the Java.

The launcher icon is an adaptive icon (`res/mipmap-anydpi-v26`): the bolt from
`tools/make_brand.py` as a vector, white on black like the desktop icon, with a
monochrome layer for themed icons.

The device needs Vulkan (any Adreno/Mali/PowerVR from the last several years)
and Android 8.0 (API 26) or newer.

## Installing and connecting

```
adb install -r app/build/android/Glint-android.apk
```

or copy the APK to the device and open it. On first run, tap the address field
(or Connect) and enter the console's address, e.g. `http://192.168.0.244:7231`;
afterwards it appears under Recent. The payload behaves exactly as for the
Windows app: load it from the home screen, 1080p output, and a real stream
death still means restart-and-jailbreak on 12.40 (see
`.ecosystem/ps5/pc-tools.md` for the console-side recipe).

Testing without a console: `node tests/mock_payload.js` serves the payload API
from a recording on the PC, and the tablet can connect to it over the LAN.

## Known limits (first release)

- No recording, screenshots, gallery, viewer or picture enhancement.
- MediaCodec output is read in byte-buffer mode, with the plane layout taken
  from the `image-data` description the decoder publishes (the colour format,
  stride and slice height only when there is none). The log
  (`files/Glint/glint.log`, pull with `adb shell run-as za.co.raavivi.glint
  cat files/Glint/glint.log`) has the decoder's output format and the layout
  used; a native crash leaves `files/Glint/crash.log`.
- Touch has no drag-to-scroll: a long Settings page scrolls with a pinch.
- The UI is scaled from the display density; on a phone in landscape the
  Settings sheet can be taller than the screen.
- Backgrounding the app stops the session (the console streams to one viewer
  at a time, so it does not keep a dead stream running); coming back to the
  app reconnects to the same console.
