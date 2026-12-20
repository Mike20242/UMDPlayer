# Building UMDPlayer

## Linux (Core Library, CLI, and GUI Player)

### Prerequisites

- CMake ≥ 3.16 and a C11 compiler (`gcc` or `clang`)
- For the optional GUI player (`tools/umdplayer/`):
  - `pkg-config`
  - `sdl3`
  - `libavcodec`, `libavutil`, `libswscale`, `libswresample` (FFmpeg)
  - `freetype2`, `fontconfig` (plus a CJK font such as `Noto Sans CJK JP` for Japanese titles)

If any GUI dependency is missing, CMake skips `psprecomp-umdplayer` and still builds the zero-dependency core library, `allegrexrecomp`, and unit tests.

### Build & Test

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j$(nproc)
ctest --test-dir build --output-on-failure
```

To build without the GUI player explicitly:

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release -DPSPRECOMP_UMD_PLAYER=OFF
cmake --build build -j$(nproc)
```

### Run

```bash
# Launch the GUI (prompts to import a UMD Video ISO)
./build/tools/umdplayer/psprecomp-umdplayer

# Or open an ISO directly
./build/tools/umdplayer/psprecomp-umdplayer "/path/to/UMD_VIDEO.iso"

# Inspect a UMD Video ISO from the CLI
./build/tools/allegrexrecomp/allegrexrecomp info "/path/to/UMD_VIDEO.iso"
```

---

## Android (`UMDPlayer`, experimental `arm64-v8a`)

### Prerequisites

- JDK 17 or 21
- Android SDK (`compileSdk 35`, `minSdk 26`, build-tools)
- Android NDK `27.2.12479018` (or override `ndkVersion` in `android/app/build.gradle`)
- CMake `3.22.1` (from the Android SDK)
- Gradle `8.10.2` (with AGP `8.7.3`)
- `curl`, `tar`, `xz`, `make` (for building the minimal ATRAC3+ decoder)

### 1. Build the minimal LGPL ATRAC3+ decoder

This downloads FFmpeg 7.1.1 into a temporary work directory and builds a single ~774 KB 16 KB-page-aligned `arm64-v8a` shared library (`libavcodec_atrac3p.so`) containing **only** the `atrac3p` decoder:

```bash
ANDROID_NDK_HOME=/path/to/ndk/27.2.12479018 \
  bash android/scripts/build_ffmpeg_atrac3p.sh
```

The script writes:
- `android/app/src/main/jniLibs/arm64-v8a/libavcodec_atrac3p.so`
- `android/third_party/ffmpeg-include/`

Both directories are git-ignored so generated binaries and upstream headers are not committed.

### 2. Build & Install the APK

```bash
JAVA_HOME=/path/to/jdk-21 \
ANDROID_HOME=/path/to/Android/Sdk \
gradle -p android assembleDebug

adb install -r android/app/build/outputs/apk/debug/app-debug.apk
```
