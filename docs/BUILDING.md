# Building UMDPlayer

## Android (`UMDPlayer`, `arm64-v8a`)

### Prerequisites

- JDK 17 or 21
- Android SDK (`compileSdk 35`, `minSdk 26`, build-tools)
- Android NDK `27.2.12479018` (or override `ndkVersion` in `android/app/build.gradle`)
- CMake `3.22.1` (from the Android SDK)
- Gradle `8.10.2` (with AGP `8.7.3`)
- Rust toolchain (`rustc` with `aarch64-linux-android` target installed, for the `#![no_std]` startup/easter-egg modules in `android/app/src/main/rust/`)
- `curl`, `tar`, `xz`, `make` (for building the minimal ATRAC3+ decoder)

### 1. Build the minimal LGPL ATRAC3+ decoder

Downloads FFmpeg 7.1.1 into a temporary directory and builds a single ~774 KB 16 KB-page-aligned `arm64-v8a` shared library (`libavcodec_atrac3p.so`) containing **only** the `atrac3p` decoder:

```bash
ANDROID_NDK_HOME=/path/to/ndk/27.2.12479018 \
  bash android/scripts/build_ffmpeg_atrac3p.sh
```

Outputs (git-ignored):
- `android/app/src/main/jniLibs/arm64-v8a/libavcodec_atrac3p.so`
- `android/third_party/ffmpeg-include/`

### 2. Build & Install the APK

```bash
JAVA_HOME=/path/to/jdk-21 \
ANDROID_HOME=/path/to/Android/Sdk \
gradle -p android assembleDebug

adb install -r android/app/build/outputs/apk/debug/app-debug.apk
```

---

## Core Library, CLI & Unit Tests (Desktop)

### Prerequisites

- CMake ≥ 3.16 and a C11 compiler (`gcc` or `clang`) — **zero external dependencies**.

### Build & Test

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j$(nproc)
ctest --test-dir build --output-on-failure

# Inspect a UMD Video ISO from the CLI
./build/tools/allegrexrecomp/allegrexrecomp info "/path/to/UMD_VIDEO.iso"
```
