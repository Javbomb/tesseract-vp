#!/usr/bin/env bash
# Builds libtvpac3.so (FFmpeg 7.1 E-AC-3 decoder, LGPL, patched: see NOTICE.md). Linux or WSL.
#   build.sh host   -> out/host/libtvpac3.so   (host tests)
#   build.sh arm    -> out/arm/libtvpac3.so    (Cube: armv7a NEON, Android API 28; NDK sysroot and a system clang with the arm builtins)
# FFMPEG_TARBALL: ffmpeg-7.1.tar.xz (downloaded to out/ when missing)
set -euo pipefail
HERE="$(cd "$(dirname "$0")" && pwd)"
OUT="$HERE/out/$1"; mkdir -p "$OUT"
TAR="${FFMPEG_TARBALL:-$HERE/out/ffmpeg-7.1.tar.xz}"
[ -f "$TAR" ] || curl -fL -o "$TAR" https://ffmpeg.org/releases/ffmpeg-7.1.tar.xz
rm -rf "$OUT/src" "$OUT/b" "$OUT/inst"; mkdir -p "$OUT/src" "$OUT/b"
tar xf "$TAR" -C "$OUT/src" --strip-components=1
patch -s -p1 -d "$OUT/src" < "$HERE/ffmpeg-7.1-tvp.patch"
patch -s -p1 -d "$OUT/src" < "$HERE/ffmpeg-7.1-mlp-guard.patch"
COMMON="--disable-everything --disable-programs --disable-doc --disable-avformat --disable-avfilter --disable-swscale --disable-network --disable-autodetect --enable-decoder=eac3 --enable-decoder=truehd --enable-parser=ac3 --enable-static --disable-shared --enable-pic --extra-cflags=-O3 --prefix=$OUT/inst"
LDF="-shared -Wl,-soname,libtvpac3.so -Wl,--exclude-libs,ALL -Wl,--version-script=$HERE/tvpac3.map -Wl,-z,relro -Wl,-z,now -Wl,--no-undefined"
cd "$OUT/b"
case "$1" in
host)
  "$OUT/src/configure" $COMMON --disable-x86asm > cfg.log 2>&1
  make -j"$(nproc)" > mk.log 2>&1 && make install >> mk.log 2>&1
  cc -O2 -fPIC -Wall -I"$OUT/inst/include" $LDF -o "$OUT/libtvpac3.so" "$HERE/tvpac3.c" \
    "$OUT/inst/lib/libavcodec.a" "$OUT/inst/lib/libswresample.a" "$OUT/inst/lib/libavutil.a" -lm ;;
arm)
  NDK=$(ls -d /mnt/c/Users/*/AppData/Local/Android/Sdk/ndk/* "$HOME"/Android/Sdk/ndk/* 2>/dev/null | tail -1 || true)
  SYS=$(ls -d "$NDK"/toolchains/llvm/prebuilt/*/sysroot | head -1)
  RT=$(ls "$SYS"/../lib/clang/*/lib/linux/libclang_rt.builtins-arm-android.a | tail -1)
  mkdir -p "$OUT/lib" && cp "$RT" "$OUT/lib/" && llvm-ar rc "$OUT/lib/libgcc.a"
  CC="clang -L$OUT/lib --target=armv7a-linux-androideabi28 --sysroot=$SYS -fuse-ld=lld -mfpu=neon -mfloat-abi=softfp"
  "$OUT/src/configure" $COMMON --enable-cross-compile --target-os=android --arch=arm --cpu=armv7-a --enable-neon \
    --cc="$CC" --ar=llvm-ar --ranlib=llvm-ranlib --nm=llvm-nm --strip=llvm-strip > cfg.log 2>&1
  make -j"$(nproc)" > mk.log 2>&1 && make install >> mk.log 2>&1
  $CC -O2 -fPIC -Wall -I"$OUT/inst/include" $LDF -o "$OUT/libtvpac3.so" "$HERE/tvpac3.c" \
    "$OUT/inst/lib/libavcodec.a" "$OUT/inst/lib/libswresample.a" "$OUT/inst/lib/libavutil.a" "$OUT/lib/libclang_rt.builtins-arm-android.a" -lm
  llvm-strip --strip-unneeded "$OUT/libtvpac3.so" ;;
esac
ls -la "$OUT/libtvpac3.so"
