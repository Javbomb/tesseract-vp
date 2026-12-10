# libtvpac3.so

`libtvpac3.so` contains FFmpeg 7.1's E-AC-3 decoder (libavcodec, libavutil, libswresample), licensed under the GNU Lesser General Public License, version 2.1 or later (`COPYING.LGPLv2.1`, shipped beside this file in the module's `licenses/libtvpac3/`). Our own code in it (`tvpac3.c`) is under the same licence. The library is a separate shared object, loaded with dlopen from the audio wrapper, so it can be replaced by a rebuilt one.

- **Source:** FFmpeg 7.1 from https://ffmpeg.org/releases/ffmpeg-7.1.tar.xz, with `ffmpeg-7.1-tvp.patch` applied to `libavcodec/ac3dec.c`. The patch adds two globals: a hook that receives each block's coefficients, and a switch that skips the inverse MDCT.
- **Configure:** `--disable-everything --disable-programs --disable-doc --disable-avformat --disable-avfilter --disable-swscale --disable-network --disable-autodetect --enable-decoder=eac3 --enable-parser=ac3 --enable-static --disable-shared --enable-pic` (ARM: `--enable-neon`, Android API 28). No `--enable-gpl` or `--enable-nonfree`.
- **Rebuild:** `bash audio/ac3lib/build.sh arm` (Linux or WSL).
- **Use:** the decoder reads the E-AC-3 stream the Cube is already passing to the receiver and reports per-object loudness for the object view. It produces no audio output.
