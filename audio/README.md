# Tesseract VP lossless audio

TrueHD Atmos (as MAT), DTS-HD MA and DTS:X bitstream from the Fire TV Cube 3 to an AV receiver, from any app that outputs it, on Fire OS 7 (PS7718).

## How it works

`audio.primary.tesseract.so` is a small wrapper around the stock Amlogic primary audio HAL. The Magisk module `tesseract_audio` adds it to `/vendor/lib/hw` and sets `ro.hardware.audio.primary=tesseract` before the audio service starts. libhardware then loads the wrapper. The wrapper dlopens the untouched stock `audio.primary.amlogic.so` and swaps a few function pointers on the structs that HAL hands back.

- No stock file is changed, and no code is patched.
- Nothing runs between calls: no thread, no polling, no frida, no ptrace.
- Video and DRM are not touched.

| Piece | What the stock Cube does | What the wrapper does |
|---|---|---|
| **Bypass** | Fire OS sends `hdmi_format=5` (Best Available) on every output open and close. The HAL then decodes or re-encodes lossless audio. | While the sink's EDID lists any bitstream format, `5` is rewritten to `6` (bypass) in `adev->set_parameters`. PCM (`0`) and Dolby Digital (`4`) are left as the user chose them. A PCM-only TV keeps `5`, so DD+ is still decoded for it. |
| **Voice DSP reference** | The far-field mic's echo reference is pointed at the HDMI TDM bus and stays there through clock changes, close and sleep. The voice DSP's capture then fails (`pcm_read -16` on card1), and vizzini, the audio HAL and logd spin at several cores. | The HAL's and voice library's own imports of `pcm_open`, `pcm_write`, `pcm_close` and `asp_command` go through the wrapper. Only those libraries' GOT entries are changed. The reference sits on the TDM-A dummy bus (`0/48000/8`) except while an HDMI output is actually writing. |
| **Raw DTS-HD** | Apps that hand Android raw `ENCODING_DTS_HD` (Plex, Jellyfin, most ExoPlayer apps, Kodi's "RAW" device) get a 48 kHz carrier, which only fits the DTS core. | The stream is opened on the stock HAL as IEC 61937 at 192 kHz 7.1, the same path Kodi's own IEC packer uses. The wrapper packs each access unit into an IEC 61937-5 type IV (0x11) HBR burst. Positions are scaled back to the content rate. This happens only when the sink lists DTS-HD 8 ch at 192 kHz. |
| **IEC position** | For 2-channel IEC 61937 (DD, DD+, DTS core and HRA from Kodi or VLC) the stock HAL counts only what MS12 has decoded and played. Its position stays at 0 from each open until the first codec burst has played, and stands still while pause bursts or zeros are written (start, seek, pause, Kodi's sync corrections). Kodi then calls the sink stuck and reopens it, or with that check off its delay grows without bound. | `iecpos.c` keeps the stock count and adds the frames written outside codec bursts (read from the IEC 61937 preambles), at most at twice real time. Codec frames the stock has not counted past the HAL's queue (its own latency plus 96 ms, 160 ms at least) count too, and are taken back as the stock catches up, so nothing counts twice. The position never passes what the stock write took and never goes back. A standby restarts the render position; the presentation position counts on from all the frames taken. 8-channel (HBR) outputs keep the stock position, which counts every frame. Only on the PS7718.5826N stock HAL, like the `ms12_out` clear. |

| **What is playing** | Nothing says which format leaves the Cube; amhdmitx calls any HBR stream "MAT". | `sniff.c` reads the headers of the first bytes of each bitstream output and of the HDMI device after each open: TrueHD Atmos (4 substreams with the 16-channel presentation), DD+ Atmos (E-AC-3 `extension_type_a`), DTS:X (the XLL X word). Results go to `vendor.media.audio.tvp.out` (the app's stream) and `vendor.media.audio.tvp.wire` (what the receiver gets), which the brain's audio chips read. Nothing is stored; at most 4 MB is looked at per open. |
| **Object view** | Nothing says how the sound is placed in the room. | `objpub.c` writes the format and bed layout to `/data/vendor/audiohal/tvp_obj.bin`, a 240-byte file the wrapper maps and the brain reads for `GET /api/objects`. A sequence counter makes each update one consistent read; the writer never waits and skips an update if another is in progress. For DD+ Atmos (raw E-AC-3 or IEC 61937) the stream stays hooked after the sniff: `objview.c` frames each write and `oamd.c` reads every frame's object metadata (OAMD, ETSI TS 103 420, in the EMDF container of ETSI TS 102 366 annex H), and the dynamic objects' position, size and gain go to the file at most every 30 ms. The parse takes about 2 µs a frame on the host PC, with no allocation or file I/O on the write. Loudness comes from the audio itself, off the write path: the write hook copies each DD+ access unit (a few KB) into a lock-free ring and returns. A worker thread at nice 10 (`objloud.c`) decodes it with `libtvpac3.so` (FFmpeg 7.1's E-AC-3 decoder, LGPL, no IMDCT; licence and source in the module'"'"'s `licenses/libtvpac3`), takes band energies from the MDCT coefficients, applies the JOC upmix matrices (TS 103 420) for each object'"'"'s energy and the downmix channels for the bed, smooths in dB and maps -60..-10 dB (re a full-scale sine) to 0..1. The levels replace the objects'"'"' metadata gain in the file; without them, or older than 300 ms, the metadata gain shows. About 46 µs a frame on the host, an estimated 1.2-1.6% of a Cube core; the worker keeps itself under 1.8% and skips access units when behind. 5.1 downmixes only: the rear pair of the bed stays 0, and a 7.1 downmix'"'"'s back channels are not read. |

Kodi and VLC in IEC mode already pack their own bursts (`ENCODING_IEC61937`, 192 kHz). For them only the bypass, the DSP fix and the IEC position matter. Raw TrueHD stays on the stock HAL's MAT encoder.

Switches (read once per audio-service start): `persist.vendor.tvp.audio` takes a comma list of `nobypass`, `nodsp`, `nodtshd`, `noheal`, `noloud` (object loudness off), `noinobj` (no object view for HDMI In) and `noiecpos` (stock position for IEC 61937 outputs). Leave it empty for everything on. `vendor.media.audio.tvp.iecpos` is read at each IEC open: `0` leaves that stream to the stock, `obs` works the position out but hands out the stock's.

## Sound lost after an HDMI mode change

The stock HAL can block a writer thread when HDMI disconnects while a sound is playing, and audioserver then aborts on its TimeCheck and stays silent after its automatic restart. `tvp_audio_watch` checks audioserver's pid every 2 s. After a new pid it waits until HDMI has been quiet for 6 s (30 s at most), then stops and starts audioserver once. At most 3 times per 10 minutes. `noheal` turns it off. The check is one small read per 2 s.

## Build, install, undo

- **Build:** `bash audio/build.sh` (NDK, ARM32, API 28). It writes `audio/out/tesseract-audio.zip`. Run `bash audio/ac3lib/build.sh arm` first (Linux or WSL, needs the FFmpeg 7.1 tarball, downloaded when missing) for the loudness decoder; without `audio/ac3lib/out/arm/libtvpac3.so` the zip is built without it. `tools/make_release.sh` packs the zip and `device/audio.sh` into `files/`.
- **Install:** the Install step installs it, active after a restart. The Setup app's **Lossless audio passthrough** button (`install/audio.ps1`) installs it and starts it at once, restarting the audio service once (about 2 s of silence) when nothing is playing.
- **On the Cube:** `sh /data/adb/cubevp/audio.sh install|live|status|remove|ftvav-on|ftvav-off`.
- **Undo:** run Remove, then restart. The property and mount go away with the restart, and nothing outside the module persists.
- **Crash guard:** three boots in a row that don't finish leave the stock HAL in place.
- **Fire TV AV:** not needed by anything. Installing ours turns off signde's Fire TV AV audio module (`disable` file), because both would steer the same things. **Remove and turn Fire TV AV back on** reverses that.

## Checking it

- `logcat -s TesseractAudio` shows:
  - the wrapped device;
  - each bypass rewrite (first three, then every 256th);
  - DSP reference moves;
  - `dtshd:` stream lines, with byte, burst and error counts at close;
  - `iecpos:` lines at each 2-channel IEC open and close: time written, of it outside codec bursts, the HAL queue allowed for, the longest stock stall bridged, and whether the stock count turned out to include pause bursts.
- `cat /proc/asound/card0/pcm1p/sub0/hw_params` shows HDMI at `rate: 192000`, `channels: 8` during TrueHD or DTS-HD MA.

Credit: signde's Fire TV AV (MIT) found the `hdmi_format` 5→6 retention and the DSP reference lifecycle. This is our own code, written from IEC 61937-5 and the Android HAL headers.

### Object view on HDMI In

HDMI In audio never reaches an output stream's write: the stock HAL moves it inside an audio patch, reading the receiver's capture port itself. The wrapper also takes that HAL's `pcm_read` and `pcm_mmap_read` (GOT, like the DSP hooks) and passes the bytes of the one card 0 capture at 2 or 8 channels to the same DD+ and TrueHD (IEC 61937 E-AC-3 and MAT) readers as the outputs. The read itself is untouched and returns first; plain PCM input costs a memchr per read.
