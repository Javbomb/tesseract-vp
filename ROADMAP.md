# Tesseract VP roadmap

*Updated 1 January 2027: Stable [20261216](https://github.com/Javbomb/tesseract-vp/releases/tag/stable) and Nightly [20261229](https://github.com/Javbomb/tesseract-vp/releases/tag/nightly) are out, with 3D, meter calibration, grain controls, a new TV menu and a phone page among what has arrived. Dynamic laser dimming, new upscaling, an HDR look for SDR films and subtitle moving are being worked on; smooth motion, two projectors and profiles per display are planned.*

This roadmap takes Tesseract VP from a tone-mapping box to a full video processor. Features are grouped by phase. Most of the processing runs in the Cube's video hardware, so features are built to cost little CPU while a film plays.

**Key:**
- ✅ **Live**: in the current Stable release (and the Nightly).
- 🌙 **Nightly**: in the current Nightly, not yet in Stable.
- 🔶 **Partly**: built or partly live, or being worked on; the rest to come.
- ⬜ **Planned**: not in a release yet.
- ➖ **Not possible** on this hardware.

---

## Phase 0: Tone mapping (where it started)

| | Feature | Details |
|---|---|---|
| ✅ | **Dynamic tone mapping with look-ahead** | <ul><li>Every frame is measured and gets its own curve.</li><li>Films are measured several frames before they are shown, to avoid flashes and pumping at scene cuts.</li><li>Small highlights are measured too.</li></ul> |
| ✅ | **1:1 wherever it can be** | <ul><li>A scene that fits the screen is shown 1:1, as mastered. One that doesn't is compressed to fit, as gently as possible: as much of the picture as it can stays 1:1, and the rest, mid-tones included when the scene is far brighter than the screen, is brought down smoothly.</li><li>Highlights roll off smoothly instead of hard clipping, the curve moves gently between scenes, and highlights whiten gently without shrinking the gamut.</li></ul> |
| ✅ | **Netflix, Disney+ and YouTube in 4K HDR** | Tone mapped like other sources, with a choice for Dolby Vision titles: our tone mapping, Dolby's own mapping, or Dolby Vision out to the display. |
| ✅ | **Look-ahead for protected video** | <ul><li>Netflix, Disney+ and other protected video is measured ahead of the screen too.</li><li>Disney+ 4K: 99.5 % of frames reached the screen with their own curve. Netflix: 95–97 %.</li><li>4K kept, with no protection errors in those tests.</li></ul> |
| ✅ | **Subtitles left out of the measurement** | Burned-in white or yellow subtitles at the bottom of the picture, and in the bars, don't count towards the scene's brightness, so they don't dim the film. On by default. |
| ✅ | **HDR10+ films** | Tone mapped from their HDR10 base, like any HDR10 film. |
| ✅ | **SDR or HDR10 out** | <ul><li>The tone-mapped picture goes out as SDR, or as HDR10 aimed at the display's peak. In HDR10, menus and subtitles are converted in at graphics white.</li><li>Nightly adds **SDR curve, HDR flag**, for projectors with separate SDR and HDR picture modes.</li></ul> |
| ✅ | **Highlights and shadows refined** | <ul><li>Highlights keep their shape up to the screen's peak.</li><li>Deep shadows stay deep, and bright scenes keep their shadow detail.</li><li>Highlight colour is fitted to the gamut, to keep saturated skin smooth.</li></ul> |
| ✅ | **Picture controls** | <ul><li>Brightness, Punch, Highlights, Highlight colour, Shadows, Depth, White-hot and Clip guard, with the tuned setting in the middle of each.</li><li>Changes ramp in smoothly.</li><li>Scene brightness and adaptation speed.</li><li>Further fine controls in the Detail view.</li></ul> |
| ✅ | **Auto black floor** | <ul><li>Films mastered with a raised black are corrected gently, so foggy or night scenes stay as graded.</li><li>Nightly adds a **Strong** choice, and **Shadow roll-off** to bring down a black that is graded too high.</li></ul> |
| 🌙 | **Highlight retention and Bright scene detail** | <ul><li>**Highlight retention** keeps more of the shapes inside bright lights: fire, explosions, lamps.</li><li>**Bright scene detail** brings back clouds, skies, snow and water in scenes that are bright all over.</li></ul> |
| 🌙 | **Dolby Vision colourist's trims** | Uses the corrections a film carries for a screen like yours, where it has ones that can be used. Off by default, with **Shot brightness from the film** beside it. |
| 🔶 | **Keep as mastered** | Choose how much of a scene stays as mastered, or leave it to Tesseract VP. Also: black floor and shadow roll-off as one setting. |
| 🔶 | **HDR look for SDR films** | An HDR-style look and wider colour for SDR films, with strength settings. |

## Phase 1: Games and output

| | Feature | Details |
|---|---|---|
| ✅ | **HDMI input** | <ul><li>A console or player on the HDMI input is tone mapped live.</li><li>HDR10, SDR and Dolby Vision, with full 4:4:4 colour.</li><li>Tesseract VP's own input screen, **Start on the HDMI input**, and **VP Mode** for a Cube used only as a video processor.</li></ul> |
| ✅ | **Low latency** | <ul><li>About 7 ms from a frame's arrival to the screen in game mode, against 41 ms with look-ahead.</li><li>**Auto low latency (ALLM)** follows the console's flag.</li><li>Nightly adds a look-ahead setting of **None**, which takes a frame of delay off.</li></ul> |
| ✅ | **Genlock** | <ul><li>The output follows the HDMI input's timing, so frames aren't dropped or repeated once it has locked.</li><li>It locks within about 40 s.</li></ul> |
| ⬜ | **Pass-through game mode** | A mode for the HDMI input that passes the picture on with as little delay as possible. |
| ✅ | **EDID builder** | <ul><li>You choose what the source is told: resolutions, refresh rates, HDR formats, peak and black, 4:2:0, bit depth and ALLM.</li><li>It is built from the receiver's EDID, so sound formats and Atmos pass untouched.</li></ul> |
| ✅ | **Output menu** | <ul><li>Colour format, bit depth, resolution, refresh rate and colour space, applied over whatever the app picks.</li><li>A mode the display can't carry is lowered automatically to what HDMI 2.0 supports.</li><li>Nightly: if a display refuses a format, the next one down is tried, with **Try again**.</li></ul> |
| ✅ | **Frame-rate matching** | <ul><li>Each film plays at its own rate (23.976 and 24.000 told apart).</li><li>Streaming apps are included, with the sound kept through the switch.</li><li>At film rates the output can go to 4:4:4 12-bit in the same switch.</li><li>Or one fixed rate for everything: 23.976, 24, 25, 29.97, 30, 50, 59.94 or 60 Hz.</li></ul> |
| 🔶 | **Frame-rate matching for protected apps, through more receivers** | <ul><li>A switch waits until the HDMI link is protected again, and the picture holds for under 3 s.</li><li>Disney+ switched on every chain we tested, with Atmos kept.</li><li>Netflix switches where the HDMI handshake is quick (straight into a display, or a fast receiver: 23.976, 24 and 25 tested in 4K with Atmos). Through slower receivers it stays at the usual rate by itself, or you can choose **Always try** or **24p at launch**.</li><li>Next: the right rate set before the film starts, through more receivers.</li></ul> |
| ✅ | **Colour space and gamut** | <ul><li>**BT.2020 out:** menus, SDR and console pictures are converted in so they don't look oversaturated.</li><li>**BT.709 out:** films' wider colours are mapped in along constant hue rather than clipped.</li><li>**Auto:** each signal is flagged as what it is.</li></ul> |
| ✅ | **Profiles with automatic rules** | Game, HDMI, Film, Video and SDR each load their own preset when the source changes. |
| ✅ | **LLDV** | Dolby Vision from apps and Kodi arrives as low-latency Dolby Vision, and our tone mapping finishes it at 24 fps, zoom included. |
| ✅ | **Dolby Vision, three modes** | <ul><li>**Off (HDR10):** our tone mapping.</li><li>**LLDV:** Dolby's processing, finished by our tone mapping.</li><li>**Dolby Vision:** Dolby's processing end to end, to a Dolby Vision display.</li></ul>For streaming apps and Kodi, through an AV receiver too. The HDMI input takes LLDV or standard Dolby Vision into our tone mapping, or passes it to the display. |
| 🌙 | **Sound and picture timing** | **Match sound to picture:** a test clip to line up each player, film rate and sound format, also by the phone app's camera and microphone. A receiver before the Cube can be told the picture delay. |
| 🔶 | **Lag measurement** | <ul><li>The delay Tesseract VP adds is measured live and shown while the HDMI input runs.</li><li>The display's own share needs a light sensor on the screen.</li></ul> |
| ➖ | **VRR pass-through** | The Cube's HDMI output can't carry variable refresh rate. |

## Phase 2: Picture quality

| | Feature | Details |
|---|---|---|
| ✅ | **Upscaling 1080p → 4K** | 1080p and smaller pictures go to 4K. Tesseract VP's own upscaling is the default on a new install, and the Cube's hardware scaler covers everything else. |
| ✅ | **Chroma upsampling** | For 4K, HDR and Dolby Vision films, 4:2:0 colour is brought to full resolution: Smooth (the default), or Fire OS's own. Almost no CPU cost. |
| ✅ | **Custom 4K upscaler for Kodi** | Tesseract VP's own upscaler takes Kodi's 1080p SDR films to 4K, doing as much as each frame rate allows. |
| 🔶 | **New upscaling and 4K sharpening** | A new upscaler of our own and sharpening for 4K pictures, for more sources, the HDMI input included. |
| ✅ | **Kodi colour upgrade** | Kodi's 8-bit SDR films up to 1080p get full 4:4:4 colour, as part of Tesseract VP upscaling. |
| ✅ | **Downscaling** | A choice of downscalers for sources such as the HDMI input. 4K HEVC films can come down to 1080p too. |
| ✅ | **Contrast and shadow detail** | **Depth** adds local contrast and shadow separation to the curve. |
| 🌙 | **Grain controls** | <ul><li>**Less grain** calms film grain and noise, on upscaled pictures and on 4K from Kodi and the HDMI input up to 30 fps.</li><li>**Add film grain** puts fine grain, with a choice of film stocks, on clean 1080p SDR films in Kodi.</li><li>Not for protected apps.</li></ul> |
| 🔶 | **Sharpening and debanding for Kodi** | New sharpening and debanding controls are being worked on. |
| 🔶 | **Sharpening and debanding for other sources** | Beyond Kodi: debanding with levels for films and the HDMI input, and sharpening for more sources. |
| ⬜ | **Smooth motion** | Less judder for 24 and 25 fps films on 60 Hz, keeping the film look. |

## Phase 3: Every picture fitted to the screen

| | Feature | Details |
|---|---|---|
| ✅ | **Black bar detection** | <ul><li>Apps, Kodi, the HDMI input, protected streams and Dolby Vision, FEL included.</li><li>Films are measured before they are shown, so a change of shape (an IMAX scene) is met on the frame it happens.</li><li>Subtitles in a bar don't fool it. Fast and Precise modes.</li></ul> |
| ✅ | **Aspect menu** | <ul><li>Fill, and picture to the top or bottom.</li><li>Anamorphic lenses (1.25, 1.33 and 1.5x).</li><li>Masking for each edge.</li></ul>It applies to every source and changes with the film's shape. |
| 🌙 | **Picture size and position** | <ul><li>Size and position as separate settings, with Full width and a Custom picture area.</li><li>For films that change shape: follow every change, settle down, or lock for the whole film.</li></ul> |
| ✅ | **Scope screens** | <ul><li>Scope zoom for 2.00, 2.20, 2.35, 2.37 and 2.40 screens.</li><li>Non-linear stretch for 16:9 through an anamorphic lens.</li><li>"Only for pictures wider than…" rules and a manual aspect override.</li></ul> |
| ✅ | **Geometry correction** | Keystone, corners, pincushion, curved screens and a point grid, for pictures up to 1080p. Off by default. |
| 🔶 | **Menus in the scope area** | <ul><li>Live: Tesseract VP's home screen, settings and Media fit inside the scope screen.</li><li>Next: the menus of other apps, and the 3D player's.</li></ul> |
| ✅ | **Subtitles kept in view** | Burned-in subtitles in a bar are recognised, and Fill keeps just enough of the bar for them. |
| 🔶 | **Subtitles moved into the picture** | On the HDMI input, subtitles a player or disc puts in the black bars are moved into the picture, for scope screens. |
| ✅ | **Lens memory automation** | The projector's own lens memories are recalled when the film's shape changes, on projectors Tesseract VP can control over the network. Recall by hand from the remote too. |

## Phase 4: Control and devices

| | Feature | Details |
|---|---|---|
| ✅ | **Control page** | <ul><li>Tone Mapping, Aspect, Input & Output, Calibration and Profiles.</li><li>The live picture, waveform and tone curve stay in view, so every change shows live.</li><li>The page's picture shows the menus and subtitles on screen too.</li></ul> |
| ✅ | **On-screen menu and settings page** | Everything on the control page is on the remote too, and a full-screen settings page runs on the Cube itself. |
| 🌙 | **New TV menu** | Nine tiles over the film, a card explaining each setting, and a waveform that follows the film. |
| ✅ | **Phone app** | <ul><li>Finds every Tesseract VP on the Wi-Fi and opens its control page or on-screen display.</li><li>**One-tap scenes:** Movie night wakes the projector and amp, picks the input and dims the lights; Off puts it all to sleep. From the app, a home-screen widget or a quick-settings tile.</li></ul> |
| 🌙 | **Phone page** | A page made for phones and iPads: what's playing, a remote with your own buttons, tools and every setting. |
| ⬜ | **Phone app that updates itself** | The Android app offers its own update when there is a newer one. |
| 🌙 | **Your own remote buttons** | Give a button its own job on a short, long or double press. |
| ✅ | **HDMI-CEC for every device** | <ul><li>The HDMI chain in signal order, with each device's power, name and input, plus the amp's volume.</li><li>One press of the remote's power button wakes or sleeps the display and amp with the Cube.</li><li>By default the display and amp turn on for a remote press or a scene, not because the Cube woke on its own.</li></ul> |
| 🔶 | **Receiver volume on screen** | The amp's own volume number shown as you change it. |
| ✅ | **Launcher** | A home screen with the glowing cube and the Cube's name, a clock with your HDMI devices, your own apps on rows you arrange, a Last played strip and one Settings tile for everything. |
| ✅ | **Media player** | Plays films from network shares, with TV shows, 3D films and disc menus. Experimental. |
| ✅ | **API and webhooks** | Events for Home Assistant or any webhook: source, playing, HDR type, output mode, picture shape. The whole network API is documented. |
| ✅ | **Several Cubes** | Every Tesseract VP on the network, one click away from the control page. |
| ✅ | **IR devices and room automation** | <ul><li>Learn any IR remote's buttons, and send them through the Cube's IR blaster.</li><li>Tie them to what plays: lights off when a film starts.</li></ul> |
| ✅ | **Checks and reports** | A setup check with fixes, a setup wizard, and a report you can send when something goes wrong. |
| ✅ | **Problem alerts** | Optional, off by default: the phone app tells you quietly, once, when an update didn't install, a version was rolled back, the Cube restarted unexpectedly or stopped answering. |

## Phase 5: Installing and updating

| | Feature | Details |
|---|---|---|
| ✅ | **Tesseract VP Setup** | <ul><li>A Windows app that prepares, backs up, unlocks and installs a Cube, with a button for every step.</li><li>Display setup: peak, colour space and receiver.</li><li>An unlocked Cube on older firmware is updated to PS7718.5826 in TWRP, keeping its apps, logins and Kodi, and root.</li><li>**Check** goes through the whole Cube and says what fixes anything that isn't right.</li><li>Restore, roll back and uninstall.</li></ul> |
| ✅ | **Windows installer** | <ul><li>One download, `Tesseract-VP-Setup.exe`: installs for your account with no administrator prompt, with a Start-menu shortcut and an uninstaller.</li><li>Google's platform-tools are downloaded on first use and checked, so there is nothing else to fetch.</li><li>Backups kept in Documents.</li></ul> |
| ✅ | **Signed self-updates** | <ul><li>Cubes update themselves from this repository's Stable or Nightly releases.</li><li>Every release is signed and checked before it installs.</li></ul> |
| ✅ | **Safe updates** | <ul><li>One-step roll back.</li><li>A watchdog that puts the previous version back if a new one keeps failing.</li><li>Backup and restore of every setting.</li><li>A rescue app for a Cube that keeps restarting: it catches the Cube and starts it as plain Fire OS.</li><li>A boot guard: boots that keep ending early start the Cube as plain Fire OS until the next install.</li><li>Nightly adds a two-day trial for each new version.</li></ul> |

## Phase 6: Calibration and projectors

| | Feature | Details |
|---|---|---|
| ✅ | **Fine calibration controls** | <ul><li>Black level, white level and gamma.</li><li>Red, green and blue gain and offset.</li></ul>Steps are finer than most displays' own, held for every source. |
| ✅ | **Output range** | Limited or Full, with the HDMI flag to match. |
| ✅ | **Gamut guardrail** | Colours are held inside BT.709, DCI-P3, BT.2020 or your display's own measured primaries. |
| ✅ | **Built-in test patterns** | Ramps, windows, average-light patches and single-pixel 4K checks, in SDR and HDR, shown tone mapped or untouched. |
| ✅ | **Separate SDR and HDR calibration** | Each has its own calibration set, picked by what is playing. |
| ✅ | **3D LUT and greyscale correction** | <ul><li>Each calibration set takes its own 3D LUT and a separate greyscale and gamma table in front of it.</li><li>Nightly: LUTs on the TV too, and saved as .cube files.</li></ul> |
| 🌙 | **Display Calibration with a meter** | <ul><li>Plug a meter into the Cube: AutoCal, or step by step, from the TV, phone or control page.</li><li>Measure, check and contrast readings, 3D LUTs, and PDF reports.</li><li>Meter corrections: make your own with a spectrometer, pick one from our list, or share yours.</li></ul> |
| 🔶 | **Calibration software (in testing)** | The Cube speaks the network pattern protocols that calibration software uses (Resolve, PGenerator and UPGCI), for Calman, HCFR, DisplayCAL and ColourSpace. Next: confirming each program. |
| ✅ | **Dynamic contrast guard** | **Highlight clipping mitigation**, for a projector's own dynamic dimming: tames small near-white peaks so the dimming doesn't clip them. |
| ✅ | **Black screen fades** | <ul><li>**Full black** turns the picture off while the film is black, on supported projectors.</li><li>**Laser Full Fade to Black** (experimental, XGIMI TITAN Noir) dims the lasers with the film.</li></ul> |
| 🔶 | **Dynamic laser dimming** | The projector's laser follows the film, for deeper blacks, on projectors Tesseract VP can control. |

## Phase 7: Beyond

| | Feature | Details |
|---|---|---|
| ✅ | **3D Blu-ray** | <ul><li>3D films (Blu-ray .iso and MVC .mkv), side-by-side and top-and-bottom files, as HDMI 3D frame packing or in the format your display takes.</li><li>Blu-ray 3D .iso files with 3D in the name open from Kodi.</li><li>Supported projectors are switched into 3D automatically.</li><li>3D from the HDMI input too.</li></ul> |
| 🔶 | **3D glasses and disc menus** | Both experimental: Bluetooth RF shutter glasses driven by the Cube, and 3D discs' own menus. |
| ⬜ | **Two Cubes, two projectors** | <ul><li>Two projectors, each fed by its own Cube, with the Cubes genlocked so every frame reaches both screens together.</li><li>**3D:** one projector per eye.</li><li>**Stacked:** both show the whole picture, for twice the light, with matched tone mapping.</li><li>**Split:** one carries the picture and the other only the highlights. They add back to the full picture with colours unchanged.</li><li>Alignment tools to line the two pictures up exactly.</li></ul> |
| ⬜ | **Profiles per display** | A Cube used with more than one display recognises the connected one and loads its own profile: peak, tone mapping and calibration. |
| ✅ | **4096x2160 output** | For projectors with 17:9 panels. |
| ⬜ | **SDR brightness with HDR10 out** | SDR sources get their own level when the output is HDR10, for displays with one brightness setting for both. |
| ⬜ | **Display roll-off model for HDR10 out** | <ul><li>An optional BT.2390 model of a display that rolls off HDR10 by itself, undone before the signal leaves, so the light still tracks PQ to the peak.</li><li>Off by default, checked with the PQ check pattern.</li></ul> |
| ✅ | **Dolby Vision with full enhancement layer (FEL)** | <ul><li>Full FEL films rebuilt to their 12-bit picture by signde's Kodi FEL, built on djnice's FEL work.</li><li>Sent as Dolby Vision to the display, or tone mapped by us.</li></ul> |
| ✅ | **Lossless audio, built in** | <ul><li>Dolby TrueHD Atmos, DTS-HD Master Audio and DTS:X go to the receiver untouched, bitstreamed, and Dolby Atmos from Netflix and Disney+ arrives as Atmos.</li><li>Built into Tesseract VP: nothing else to install, and it stays up to date with it.</li><li>The signal card shows the format going out, and **Atmos object view** shows the sound objects moving.</li></ul> |
