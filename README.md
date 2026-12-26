<p align="center">
  <img src="app/assets/airtizen-logo.svg" width="128" height="128" alt="AirTizen logo">
</p>

<h1 align="center">AirTizen</h1>

<p align="center">
  <b>AirPlay receiver for Samsung Tizen TVs.</b><br>
  Music, screen mirroring, video and photos from iPhone, iPad and Mac. No Apple TV, no PC relay.
</p>

<p align="center">
  <a href="https://github.com/MrHumanRebel/airtizen/releases"><img alt="Latest release" src="https://img.shields.io/github/v/release/MrHumanRebel/airtizen?include_prereleases&label=release"></a>
  <img alt="Platform" src="https://img.shields.io/badge/Samsung-Tizen%202.4%2B-1428A0">
  <a href="https://github.com/MrHumanRebel/airtizen/releases"><img alt="Downloads" src="https://img.shields.io/github/downloads/MrHumanRebel/airtizen/total?label=downloads&color=success"></a>
  <a href="LICENSE"><img alt="License" src="https://img.shields.io/badge/license-MIT%20%2B%20third--party-blue"></a>
  <a href="https://buymeacoffee.com/mrhumanrebel"><img alt="Buy me a coffee" src="https://img.shields.io/badge/Buy%20me%20a%20coffee-FFDD00?logo=buymeacoffee&logoColor=black"></a>
</p>

<p align="center">
  <img src="docs/screenshots/now-playing.jpg" alt="AirTizen Now Playing screen" width="900">
</p>

## Support development

AirTizen is free. If it saves you an Apple TV, a coffee keeps it going.

<p align="center">
  <a href="https://buymeacoffee.com/mrhumanrebel"><img src="https://cdn.buymeacoffee.com/buttons/v2/default-yellow.png" alt="Buy me a coffee" height="60"></a>
</p>

Crypto donations are welcome too.

| Coin | Network | Address |
|---|---|---|
| BTC | Bitcoin | `bc1qw8067uqjgn5j95tfmtk3pghn9r94qvsvz936kx` |
| ETH | Ethereum (ERC-20) | `0x833fDa46498C7346B88C1166053Cb277f2299a38` |
| USDT | Ethereum (ERC-20) | `0x833fDa46498C7346B88C1166053Cb277f2299a38` |

Send each coin only on the network listed next to it.

## Features

- **AirPlay music** with lossless ALAC and AAC, a full-screen Now Playing view with artwork, an artwork-colored background, progress and codec info.
- **Screen mirroring** from iPhone, iPad and Mac, decoded by the TV's hardware H.264 decoder. It recovers by itself from stalls, rotation, a sleeping sender screen and new streams. Pictures squarer than the TV (an iPad in landscape) can fill, stretch or keep their shape; the **Green** button switches while mirroring.
- **Video and photo sharing:** AirPlay video from apps, including the YouTube app (HLS up to 1080p H.264), and photos.
- **Five Now Playing styles** with music-reactive visualizers, plus Dark and Light appearance.
- **Equalizer, graphic or parametric** (**Mode** in the Equalizer): a 32-band graphic EQ, 20 Hz–20 kHz, ±12 dB, with presets; or a parametric EQ with only the points you add, up to 32, each a peak, low or high shelf, low pass or high pass, 10 Hz–22 kHz, −24 to +12 dB, Q 0.1–20 (RBJ biquads, in order). Both are on the phone remote too. It processes in 64-bit floating point with dither and is bit-perfect when flat or off. Settings are saved on the TV.
- **Audio engine:** loudness normalization (BS.1770) before the EQ that only turns loud tracks down, once per track, so dynamics stay intact; level match after the EQ (0 dB line level); a lookahead limiter at −1 dBFS against clipping; an optional volume boost (+6 or +10 dB, off by default).
- **Dolby Digital and DTS output** (optional, **Audio output** menu): music goes to a decoder on the TV's optical or HDMI ARC output, for example a Logitech Z906, as a 2.1 or 4.1 AC-3 (448 kb/s) or DTS (1.4 Mb/s) bitstream, played by the TV's own media player, which passes it on. The stereo source is resampled to 48 kHz and upmixed (rear ambience from the stereo difference with an adjustable rear delay in ms or metres, bass below an adjustable crossover, 60–120 Hz in 10 Hz steps, default 120 Hz, Linkwitz-Riley with a slope of 12, 24 (default) or 48 dB per octave, only to the subwoofer and the rest only to the speakers). Time alignment for speakers at different distances: front and subwoofer delay 0–20 ms each, the rear delay counted from the fronts, in 1 ms, 0.1 ms or 0.1 m steps, and the rears' and the subwoofer's polarity can be inverted. **Speaker levels** for the front pair, the rear pair and the subwoofer, −12 to +6 dB in 0.5 dB steps, set the balance; the volume moves them all together. A **test signal** (pink noise, or a sine at 20 Hz–20 kHz, −20 dBFS RMS) plays on each speaker on its own or on any together, through the same alignment, to set level, distance and phase by ear or with a meter. **Align speakers** on the phone remote measures the delays and polarities with the phone's microphone and sets them. EQ and volume run before the encoder. Screen mirroring, video and photos stay PCM.
- **Output meter** (optional, any style): peak and RMS level of what goes to the TV; red only at 0 dBFS.
- **Govee light** (optional): a Govee light in the room shows the album's main colours while music plays, over Govee's LAN API. Off by default; when off, its code is not even loaded.
- **WLED light** (optional): the same album colours on a WLED strip, found by mDNS and driven by WLED's realtime UDP protocol; WLED returns to its own effect two seconds after AirTizen stops. Off by default.
- **DLNA / UPnP renderer**: Android and Windows can cast to AirTizen too: BubbleUPnP and other DLNA apps, or **Cast to Device** in Windows Explorer and Media Player. Videos and music are played by the TV's media player, as AirPlay video is; photos are not shown.
- **Snapcast multiroom**: AirTizen joins a Snapcast server as a client and plays in sync with the other rooms, through the EQ and the Dolby Digital / DTS output like AirPlay music. Home Assistant's Snapcast integration (and Music Assistant) controls its volume, mute and group like any other room. FLAC and 16-bit PCM streams.
- **AirTizen Remote**: scan the QR code on the TV with an iPhone or Android phone, or sign in on a computer's browser with the 6-digit code the TV shows, and control the equalizer, output, lighting, receiver and settings. Any number of phones and computers at once; only those that scanned or signed in get in. Off by default.
- **AutoEq and REW import, backup:** the phone remote loads a headphone or room correction file into the parametric EQ, and saves every setting to a file for a reinstall.
- **One sender at a time.** A new device takes over cleanly. Skipping tracks keeps the connection.
- **Remote-first UI.** Arrows, OK and Back reach every control. A pointer or mouse works too.
- **Light on old TVs.** Nothing is logged unless Developer mode is on. If the receiver crashes or stops responding, the app restarts itself.
- **Reset:** Settings can reset every setting or delete all logs.
- **One `.wgt` file.** The native receiver and codecs are bundled, so the TV needs nothing else installed.

## Screenshots

### Now Playing styles

Seven styles, chosen in **Settings → Style**. The visualizers react to the music itself, measured before EQ and volume; Analog VU shows an amplifier with two needle meters, the cover rising out of the slot on top: output per channel (after EQ and volume), real VU ballistics (300 ms, slight overshoot), 0 = −14 dBFS RMS (AES-17), and each channel's held peak, red at −1 dBFS.

**Lyrics** shows the song's time-synced lyrics beside a smaller cover: the sung line lights word by word, the next lines wait below, and a short gap shows as three dots. The lyrics come from [LRCLIB](https://lrclib.net), a free community database with no account or key; only in this style does the TV send it the song's artist, title, album and length. Only the current song's lyrics are held in memory, nothing is stored. Songs LRCLIB does not know keep the Elegant layout. Word timing is estimated across each line, since LRCLIB times lines, not words.

| Elegant Android Auto (default) | Dual Colour |
|---|---|
| <img src="docs/screenshots/now-playing.jpg" alt="Elegant Android Auto style with wave progress" width="440"> | <img src="docs/screenshots/style-dual.jpg" alt="Dual Colour style with an artwork-coloured visualizer" width="440"> |
| **Vinyl Expand** | **Modern Bars** |
| <img src="docs/screenshots/style-expand.jpg" alt="Vinyl Expand style with the record out of its sleeve" width="440"> | <img src="docs/screenshots/style-bars.jpg" alt="Modern Bars style with a bar visualizer" width="440"> |
| **Vinyl** | **Analog VU** |
| <img src="docs/screenshots/style-vinyl.jpg" alt="Vinyl style with a ring visualizer around a spinning record" width="440"> | <img src="docs/screenshots/style-vu.jpg" alt="Analog VU style: the cover rising out of an amplifier with two needle meters" width="440"> |
| **Lyrics** | |
| <img src="docs/screenshots/style-lyrics.jpg" alt="Lyrics style: synced lyrics beside the cover, the sung line lit word by word" width="440"> | |

### Home and menus

Dark and Light appearance; the menu blurs the screen behind it.

| Home (Dark) | Home (Light) |
|---|---|
| <img src="docs/screenshots/home.jpg" alt="Home screen, dark" width="440"> | <img src="docs/screenshots/home-light.jpg" alt="Home screen, light" width="440"> |
| **Menu** | **Settings** |
| <img src="docs/screenshots/menu.jpg" alt="Sidebar menu" width="440"> | <img src="docs/screenshots/settings.jpg" alt="Settings with style and appearance" width="440"> |
| **Phone remote** | **Receiver** |
| <img src="docs/screenshots/phone-remote.jpg" alt="Phone remote pairing: QR code and 6-digit sign-in code" width="440"> | <img src="docs/screenshots/receiver.jpg" alt="Receiver: AirPlay name, track change and iPad screen fit" width="440"> |
| **Equalizer (graphic)** | **Equalizer (parametric)** |
| <img src="docs/screenshots/equalizer.jpg" alt="32-band graphic equalizer" width="440"> | <img src="docs/screenshots/equalizer-parametric.jpg" alt="Parametric equalizer with three points" width="440"> |
| **Audio output** | |
| <img src="docs/screenshots/audio-output.jpg" alt="Audio output: Dolby Digital 4.1, speaker levels, time alignment and test signal" width="440"> | |

## Compatibility

| | |
|---|---|
| Senders | iPhone, iPad, Mac (AirPlay audio, screen mirroring, video, photos) |
| Not supported | AirPlay 2 multiroom, DRM-protected video (for example streaming apps that block AirPlay), photo slideshows |

### Tested TVs

Reported by users in [Issues](https://github.com/MrHumanRebel/airtizen/issues) and [pull requests](https://github.com/MrHumanRebel/airtizen/pulls?q=is%3Apr). The last column is the newest report.

| TV | Year, Tizen | Report |
|---|---|---|
| Samsung UE65MU6100 | 2017, 3.0 | Works (the developer's TV) |
| Samsung UE55KU6100 | 2016, 2.4 | Music, photos, mirroring from iPhone and Mac at 1080p, decoded in software: see [Tizen 2.4](#tizen-24-2016-tvs). Mirroring tested with this 3.x version; music and photos with the same changes on 2.5.3 |
| Samsung QE49Q7CAM (Q7C) | 2017, 3.0 | Mirroring works, direct hardware decoding ([#27](https://github.com/MrHumanRebel/airtizen/pull/27)) |
| Samsung UN43MU6100 | 2017, 3.0 | Music, mirroring from iPhone, iPad and Mac work ([#31](https://github.com/MrHumanRebel/airtizen/pull/31)) |
| Samsung MU8500 (Series 8) | 2017, 3.0 | Works after installing with Apps2Samsung 3.0.0 ([#26](https://github.com/MrHumanRebel/airtizen/issues/26)) |
| Samsung UA43N5300 | 2018, 4.0 | Mirroring works with the start-up keyframe fix ([#29](https://github.com/MrHumanRebel/airtizen/pull/29)) |
| Samsung UN55MU7000 | 2017, 3.0 | Mirroring froze after the first frames in 2.5.3; fixes in 2.5.4, not yet confirmed ([#30](https://github.com/MrHumanRebel/airtizen/issues/30)) |
| Samsung UE55MU6170 | 2017, 3.0 | Same mirroring freeze in 2.5.3; fixes in 2.5.4, not yet confirmed ([#30](https://github.com/MrHumanRebel/airtizen/issues/30)) |
| Samsung UE65MU6405 | 2017, 3.0 | Receiver starts and is found; mirroring failed in 2.2.31, newer versions not reported ([#22](https://github.com/MrHumanRebel/airtizen/issues/22)) |
| Samsung QA75Q8CAM (Q8C) | 2017, 3.0 | Receiver starts and is found in 2.2.29, newer versions not reported ([#20](https://github.com/MrHumanRebel/airtizen/issues/20)) |

Other Tizen TVs with NaCl support (2017–2018 models) are likely to work. Please report yours in [Issues](https://github.com/MrHumanRebel/airtizen/issues), working or not, with the TV model and AirTizen version.

### Tizen 2.4 (2016 TVs)

These TVs lack a hardware `PPB_VideoDecoder` for NaCl apps (hardware-only fails with `code=-12`), so on Tizen 2.x only AirTizen:

- goes on when the TV refuses the multicast TTL (`mdns_ttl_failed_errno_22`);
- decodes mirroring in hardware at 1080p / 30 fps through Samsung's `PPB_MediaPlayer_Samsung` + `PPB_ESDataSource_Samsung` (`1.0`) elementary-stream player, rendering behind the transparent page while menus and overlays remain visible on top;
- automatically falls back to software `PPB_VideoDecoder` if the Samsung media player interface is unavailable or returns an error (rewriting full-range SPS to limited range to avoid `code=-15`, capping to 24/15 fps, throttling TCP receive buffers, and restarting once idle after a decoder error).

Other TVs use none of this.

## Installation

You need a computer on the same network as the TV.

### AirTizen Installer

The installer needs no Tizen Studio and no setup. It finds the Samsung TVs on your network, downloads the latest AirTizen and installs or updates it on the TV you choose. If a TV still needs Developer Mode, it shows the steps and the address to enter. It can also install another `.wgt` file.

<img src="docs/screenshots/installer.jpg" alt="AirTizen Installer with one TV ready to install and one that needs Developer Mode" width="560">

| System | Download | First start |
|---|---|---|
| Windows 10, 11 | [AirTizen-Installer.exe](https://github.com/MrHumanRebel/airtizen/raw/main/installer/bin/AirTizen-Installer.exe) | If SmartScreen warns: **More info → Run anyway** |
| macOS 12 or later (Intel, Apple silicon) | [AirTizen-Installer-macos.zip](https://github.com/MrHumanRebel/airtizen/raw/main/installer/bin/AirTizen-Installer-macos.zip) | If macOS blocks it: **System Settings → Privacy & Security → Open Anyway**. Allow access to the local network |
| Linux x86-64 | [AirTizen-Installer-linux-x86_64.tar.gz](https://github.com/MrHumanRebel/airtizen/raw/main/installer/bin/AirTizen-Installer-linux-x86_64.tar.gz) | Unpack and run `AirTizen-Installer` |
| Linux ARM64 | [AirTizen-Installer-linux-arm64.tar.gz](https://github.com/MrHumanRebel/airtizen/raw/main/installer/bin/AirTizen-Installer-linux-arm64.tar.gz) | Unpack and run `AirTizen-Installer` |

On macOS and Linux its window opens in your browser; it can be reached only from your own computer. The warnings appear because the programs are not signed with a paid certificate.

### Manual installation with Tizen Studio

The steps below use Samsung's own tools instead of the installer. They take about 10 minutes the first time.

### 1. Download

Get `AirTizen.wgt` from the [latest release](https://github.com/MrHumanRebel/airtizen/releases).

### 2. Install Tizen Studio

Install [Tizen Studio with CLI](https://developer.samsung.com/smarttv/develop/getting-started/setting-up-sdk/installing-tv-sdk.html) (Windows, macOS or Linux). On Windows, also install the Visual C++ Redistributable for Visual Studio 2013 (x86 and x64).

The tools used below are in:

| OS | `sdb` | `tizen` |
|---|---|---|
| Windows | `C:\tizen-studio\tools\sdb.exe` | `C:\tizen-studio\tools\ide\bin\tizen.bat` |
| macOS | `~/tizen-studio/tools/sdb` | `~/tizen-studio/tools/ide/bin/tizen` |
| Linux | `~/tizen-studio/tools/sdb` | `~/tizen-studio/tools/ide/bin/tizen` |

### 3. Turn on Developer Mode on the TV

1. Find your computer's IP address (for example `192.168.1.20`).
2. On the TV, open **Apps** and type **1 2 3 4 5** on the remote.
3. Switch **Developer mode** to **On**. Enter your computer's IP address and select **OK**.
4. Restart the TV: hold the power button until it turns off and on again.
5. Note the TV's IP address: **Settings → General → Network → Network Status → IP Settings**.

Samsung's guide: [Connecting the TV and SDK](https://developer.samsung.com/smarttv/develop/getting-started/using-sdk/tv-device.html).

### 4. Connect and install

```bash
sdb connect <TV_IP>
```

The output should be `connected to <TV_IP>:26101`. Then get the TV's target name:

```bash
sdb devices
```

Install from the folder that contains `AirTizen.wgt`.

Windows:

```bat
C:\tizen-studio\tools\ide\bin\tizen.bat install -n AirTizen.wgt -t <TV_NAME>
```

macOS and Linux:

```bash
~/tizen-studio/tools/ide/bin/tizen install -n AirTizen.wgt -t <TV_NAME>
```

On Linux or macOS with the SDK tools on `PATH`, the helper script connects, installs and checks the result:

```bash
scripts/install-to-tv.sh <TV_IP> /path/to/AirTizen.wgt <TV_NAME>
```

AirTizen then appears under **Apps**. You can move it to the home bar.

### Troubleshooting

- **`sdb devices` shows only `List of devices attached`.** Check that the TV and computer are on the same network and that Developer Mode has your computer's IP. Then run `sdb connect <TV_IP>` again.
- **The install fails with a certificate error.** A copy signed with a different certificate is already installed. Uninstall AirTizen from the TV's **Apps** settings, not just from the home bar, and install again.
- **The install fails with `install failed[118]`.** See [TV installation troubleshooting](docs/TV_INSTALL_TROUBLESHOOTING.md). Keep the full log.
- **The receiver does not appear on the iPhone.** Keep AirTizen open on the TV, check that both devices use the same Wi-Fi, and reopen the AirPlay menu. See [startup troubleshooting](docs/TV_STARTUP_TROUBLESHOOTING.md).
- **The TV menu still shows an old AirTizen icon after upgrading.** The TV caches app icons. Uninstall AirTizen, unplug the TV for 30 seconds, then install again.
- **Developer Mode turned itself off.** Some firmware disables it after a while. Turn it on again; AirTizen stays installed.

## Using AirTizen

1. Open **AirTizen** on the TV.
2. On the iPhone or iPad, open **Control Center** and tap **AirPlay** (music) or **Screen Mirroring**. On a Mac, use the AirPlay or Screen Mirroring menu.
3. Choose **AirTizen TV**.

| Remote button | Action |
|---|---|
| **OK**, **◀** or **Red** | Open the menu |
| **▲ ▼** | Move between items |
| **▶** / **OK** | Open the selected panel or activate a button |
| **Back** | Go back or close the menu. During mirroring, stop the stream |
| **Green** | During mirroring: iPad screen fit (Fill, Stretch, Original) |
| **Blue** | Diagnostics (with Developer mode on) |
| **Play/Pause, ⏮, ⏭** | Control the phone's playback (when the sender supports remote control) |

**Equalizer:** select the band strip, then **◀ ▶** chooses a band, **▲ ▼** changes it by 0.5 dB and **OK** resets it to 0 dB. **Preset** cycles through Flat, Bass Boost, Warm, Vocal, Bright, Loudness, Classical, Electronic and Late Night.

**Equalizer options:** **Level match** keeps the output as loud as the input whatever the EQ curve; **Loudness** evens out tracks; **Volume boost** adds +6 or +10 dB into the limiter.

**Audio output:** choose **Dolby Digital** or **DTS** (press OK twice) and **2.1** or **4.1**. On the TV, set Sound Output to Optical or HDMI ARC and Digital Output Audio Format to Dolby Digital (DTS for DTS) or Auto; the decoder's Dolby or DTS light shows when it works. The stream goes to the TV's media player (fragmented MP4 through Media Source Extensions), so music plays about half a second later than with PCM. If the TV's player does not play a format, the menu says so; DTS in particular depends on the model.

**Track change** (in **Receiver**): **Off**; **Gapless**, no silence between tracks; or **Fade**, Gapless with the old track fading out over its last 2 seconds and the next fading in over 1 second. AirPlay sends the next track only after the old one ends, so the two never overlap: a fade, not a crossfade.

**Test signal** (in **Audio output**): turn the volume down first. **Pink noise** for levels; **Sine** with **−/+** in third-octave steps. Choose the speakers, or **All speakers**. To check the subwoofer's phase, play the front left and the subwoofer together at the crossover frequency and flip **Sub polarity** or change **Sub delay**: in phase, the bass is fullest. For one speaker alone use 250 Hz or higher: below the crossover its sound belongs to the subwoofer, and a small-speaker system such as the Z906 sends whatever bass is left there itself. It stops when you leave the menu, after 10 minutes, or when AirPlay plays. It skips EQ and volume; in PCM, only left and right.

**Govee light:** turn on **LAN Control** for the light in the Govee Home app, then **Lighting → Govee light**. The TV and the light must be on the same network. Brightness and, with several lights, which one to use are set there. The light gets its own colour back when AirTizen closes.

**WLED light:** **Lighting → WLED light**. The WLED device must be on the same network with mDNS on (the default). A light switched off in WLED stays off.

**DLNA (Android, Windows):** keep AirTizen open; it appears as a media renderer under the receiver's name. On Windows: right-click a video or music file → **Cast to Device**. On Android: choose AirTizen as the renderer in BubbleUPnP or a similar app. The phone or PC must be on the same network. Pause, seek and stop work from the sender; volume is set with the TV remote.

**Snapcast multiroom:** **Protocols → Snapcast multiroom: On**. The server is found automatically; enter its address (for example 192.168.1.10) if it is not. The server's codec must be `flac` (the default) or `pcm` with `sampleformat = 48000:16:2`. To line this TV up with the other rooms, set its latency in Snapweb or Home Assistant (a positive value plays earlier). An AirPlay sender takes over while it plays.

**Align speakers** (phone remote, **Audio output**, with Dolby Digital or DTS): stop the music, tap it, allow the microphone and lay the phone where your head is when you listen. The TV plays a sweep on each speaker, twice, about 40 seconds in all; the phone works out the front, rear and subwoofer delays and both polarities, and sets them on the TV. The recording stays on the phone. The rears end up 12 ms after the fronts. Left and right never play together. Phase and level over frequency then show on the phone and the TV: front, subwoofer, rear, and front and subwoofer together, before and after. The better the alignment, the closer the front and subwoofer phase curves run around the crossover (the dashed line), and the fuller the sum there. Set the levels, crossover and slope first: measure again after changing the crossover. **Undo** brings back the settings from before.

<img src="docs/screenshots/speaker-alignment.jpg" alt="Speaker alignment on the TV: phase and level of front, subwoofer and rear, and their sum (simulated room)" width="640">

**Protocols:** **Menu → Protocols** turns DLNA / UPnP, Snapcast and the phone remote on or off one by one. A protocol that is off is not started, so it uses no memory or network. AirPlay is the receiver itself: stop it in **Receiver**.

**AirTizen Remote:** **Menu → Phone remote → Phone remote: On**, then scan the QR code with the phone's camera. On a computer, open the address the TV shows and enter the 6-digit code. The code changes each time AirTizen starts; five wrong codes lock sign-in for 30 seconds, and after twenty the TV shows a new code. The phone or computer must be on the same network. It presses the same buttons as the TV remote, so every setting stays in sync. **New code** signs out every phone and computer; **Off** closes the phone port's access.

**AutoEq / REW import** (phone remote, **Equalizer → Import AutoEq or REW file**): pick AutoEq's `ParametricEQ.txt`, REW's **Export filter settings as text** (equaliser **Generic**), or an Equalizer APO file with up to 32 filters. It replaces the parametric points; **Undo import** brings the old ones back until AirTizen restarts. Peak, shelf, low pass and high pass filters are used; others are left out, and the phone says how many. Level match does the work of the file's preamp. Files with separate left and right filters are not supported.

**Backup** (phone remote, **Settings → Backup**): **Save settings to a file** stores every setting: equalizer, output, speaker delays and levels, style, lights and protocols. After a reinstall, pair the phone again and choose **Restore from a file**; AirTizen restarts with those settings. The phone pairing and the MQTT password are not in the file.

**Diagnostics:** **Settings → Developer mode** shows receiver logs, protocol state, audio gaps and mirroring latency. With Developer mode off, nothing is logged. The log of the previous run is kept, so a freeze can be read after a restart.

## Building from source

Requirements: Linux, GCC/G++, CMake 3.19–3.x, Make, pkg-config, Python 3.12+, Node.js and curl. The build downloads a checksum-pinned minimal FFmpeg 7.1.5.

```bash
python3 -m pip install -r requirements-dev.txt
./scripts/build-local.sh
python3 -m playwright install --with-deps chrome
CHROMIUM_CHANNEL=chrome python3 scripts/test-all.py
```

`scripts/test-all.py` runs every suite in parallel on all cores (about 20 s on 16 cores); `--nacl` also builds and checks the ARM receiver. Each suite gets its own network namespace (`unshare -rn`), so the receiver's fixed ports never collide. Without namespaces it runs them one after another. The ARM receiver for the TV is built with `scripts/build-nacl-receiver.sh`, which downloads Samsung's pinned Pepper 47 SDK. See [single-WGT runtime](docs/SINGLE_WGT_RUNTIME.md).

To run the receiver on a Linux host for development:

```bash
native/build/airtizen_runtime "AirTizen TV"
./scripts/check-runtime-status.sh
```

Host audio is a silent test sink.

### Releases

GitHub Actions builds, signs and verifies the package when a `vX.Y.Z` tag is pushed, or on demand; the test suites run locally before every push. A manual run on `main` publishes an experimental prerelease. External dependencies (Samsung SDK, FFmpeg, Tizen CLI) are cached. A release carries only the signed `AirTizen.wgt` (GitHub lists its SHA-256). Its source is this repository at the release tag; the bundled FFmpeg is upstream n7.1.5 (commit `3a0867c2bfda4a4d4309ca1a8cbdc6175e67f587`) with one DTS table entry corrected by `scripts/patch-ffmpeg-dts-lfe.py`. Other pushes and pull requests do not start a build.

The installers are kept ready-made in `installer/bin` and are not part of a release; every release page links to them (`docs/RELEASE_INSTALLER.md`). After a change in `installer/`, start the **Build the AirTizen installers** workflow by hand: it builds all three platforms and commits them there. Locally: `installer/build.ps1` on Windows (`-Test` runs its self-test), `installer/unix/build.sh` with [Go](https://go.dev/dl/) for Linux and macOS (tests on Linux: `go test` in `installer/unix`).

The default package is signed with the public AirTizen community author and the Samsung SDK public distributor, like other sideloaded Tizen apps. Optional private signing identities are described in [BUILD_GITHUB_ACTIONS.md](docs/BUILD_GITHUB_ACTIONS.md).

### How it works

The WGT contains the TV UI (`app/`, ES5 for Tizen 2.4 and 3.0) and a statically linked ARM NaCl module (`receiver/receiver_arm.nexe`). The module runs the AirPlay/RAOP protocol, mDNS discovery and the ALAC/AAC decoders, and outputs PCM through PPAPI. Mirroring uses the PPAPI hardware H.264 decoder with GLES2 presentation; a TV-local HLS path is the fallback. The UI talks to the receiver over an authenticated loopback control API ([control channel](docs/CONTROL_CHANNEL.md)).

- `app/`: TV UI
- `native/`: receiver, control API, mDNS, EQ and PPAPI audio/video hosts
- `third_party/AirPlayServerLib/`: bundled receiver, codec and crypto sources
- `tests/`: native, protocol, browser and packaging tests
- `installer/`: Windows installer (C#, WPF) and, in `unix/`, the Linux and macOS one (Go)
- `scripts/`: build, versioning, staging, signing and install helpers

More: [production readiness](docs/PRODUCTION_READINESS.md), [mirroring validation](docs/DIRECT_VIDEO_VALIDATION.md), [photo protocol](docs/PHOTO_PROTOCOL.md), [release notes](docs/RELEASE_NOTES.md).

## License

AirTizen's own code is MIT licensed. The bundled third-party components have their own licenses, and the combined native binary is not MIT-only. See [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md).

AirTizen is an independent project. It is not affiliated with, endorsed, certified or licensed by Apple, Samsung, Dolby, DTS or any other company named here.

- AirPlay, iPhone, iPad, Mac and macOS are trademarks of Apple Inc. Samsung and Tizen are trademarks of Samsung Electronics Co., Ltd.
- Dolby, Dolby Digital and the double-D symbol are trademarks of Dolby Laboratories Licensing Corporation. DTS is a trademark of DTS, Inc. AirTizen is not a Dolby- or DTS-certified product: its AC-3, E-AC-3 and DTS streams come from FFmpeg's open-source encoders, and the names only describe the formats the receiving decoder accepts.
- Logitech is a trademark of Logitech. Android, YouTube and Google are trademarks of Google LLC. Windows is a trademark of Microsoft Corporation. Govee is a trademark of Shenzhen Intellirocks Tech. Co., Ltd. Home Assistant is a trademark of the Open Home Foundation. GitHub is a trademark of GitHub, Inc. UPnP is a trademark of the Open Connectivity Foundation. Mbed TLS is a trademark of Arm Limited. Wi-Fi is a trademark of the Wi-Fi Alliance.
- All other names are the property of their owners and are used only to describe compatibility.
