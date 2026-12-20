#!/usr/bin/env bash
# Builds a minimal LGPL-2.1+ arm64-v8a libavcodec + libavutil containing ONLY
# the ATRAC3+ (atrac3p) audio decoder, for use by the experimental Android UMDPlayer.
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "$0")" && pwd)"
ANDROID_DIR="$(cd "$SCRIPT_DIR/.." && pwd)"
WORK_DIR="${WORK_DIR:-/tmp/umdplayer-ffmpeg-build}"
NDK="${ANDROID_NDK_HOME:-/home/giabao/Android/Sdk/ndk/27.2.12479018}"
API="${ANDROID_API:-26}"
FFMPEG_VER="7.1.1"
FFMPEG_URL="https://ffmpeg.org/releases/ffmpeg-${FFMPEG_VER}.tar.xz"
PREFIX="$WORK_DIR/prefix-arm64"
OUT_LIB="$ANDROID_DIR/app/src/main/jniLibs/arm64-v8a"
OUT_INC="$ANDROID_DIR/third_party/ffmpeg-include"

TOOLCHAIN="$NDK/toolchains/llvm/prebuilt/linux-x86_64"
CC="$TOOLCHAIN/bin/aarch64-linux-android${API}-clang"
AR="$TOOLCHAIN/bin/llvm-ar"
RANLIB="$TOOLCHAIN/bin/llvm-ranlib"
STRIP="$TOOLCHAIN/bin/llvm-strip"
NM="$TOOLCHAIN/bin/llvm-nm"

mkdir -p "$WORK_DIR" "$OUT_LIB" "$OUT_INC"

TARBALL="$WORK_DIR/ffmpeg-${FFMPEG_VER}.tar.xz"
if [ ! -f "$TARBALL" ]; then
    echo "Downloading FFmpeg ${FFMPEG_VER}..."
    curl -fL "$FFMPEG_URL" -o "$TARBALL"
fi

SRC_DIR="$WORK_DIR/ffmpeg-${FFMPEG_VER}"
if [ ! -d "$SRC_DIR" ]; then
    echo "Extracting..."
    tar -xf "$TARBALL" -C "$WORK_DIR"
fi

BUILD_DIR="$WORK_DIR/build-arm64"
rm -rf "$BUILD_DIR" "$PREFIX"
mkdir -p "$BUILD_DIR"
cd "$BUILD_DIR"

echo "Configuring minimal LGPL ATRAC3+ decoder (arm64-v8a, API ${API})..."
"$SRC_DIR/configure" \
    --prefix="$PREFIX" \
    --target-os=android \
    --arch=aarch64 \
    --enable-cross-compile \
    --cc="$CC" \
    --ar="$AR" \
    --ranlib="$RANLIB" \
    --strip="$STRIP" \
    --nm="$NM" \
    --sysroot="$TOOLCHAIN/sysroot" \
    --extra-cflags="-O2 -fPIC -DANDROID" \
    --extra-ldflags="-Wl,-z,max-page-size=16384" \
    --disable-shared \
    --enable-static \
    --enable-small \
    --enable-pic \
    --disable-programs \
    --disable-doc \
    --disable-everything \
    --disable-network \
    --disable-autodetect \
    --disable-avdevice \
    --disable-avformat \
    --disable-avfilter \
    --disable-swscale \
    --disable-swresample \
    --disable-asm \
    --enable-decoder=atrac3p

echo "Building..."
make -j"$(nproc)"
make install

echo "Linking single tiny LGPL libavcodec_atrac3p.so..."
"$CC" -shared -o "$OUT_LIB/libavcodec_atrac3p.so" \
    -Wl,-soname,libavcodec_atrac3p.so \
    -Wl,-z,max-page-size=16384 \
    -Wl,--whole-archive "$PREFIX/lib/libavcodec.a" "$PREFIX/lib/libavutil.a" \
    -Wl,--no-whole-archive \
    -lm -llog -Wl,--gc-sections
"$STRIP" --strip-unneeded "$OUT_LIB/libavcodec_atrac3p.so"

rm -rf "$OUT_INC/libavcodec" "$OUT_INC/libavutil"
cp -r "$PREFIX/include/libavcodec" "$OUT_INC/"
cp -r "$PREFIX/include/libavutil"  "$OUT_INC/"

ls -lh "$OUT_LIB/libavcodec_atrac3p.so"
echo "Done!"
