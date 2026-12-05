# AirTizen

An experimental AirPlay receiver for Samsung UE65MU6100 / Tizen 3.0, with a TV remote friendly web UI and a native receiver core.

**Experimental: production acceptance on UE65MU6100 remains outstanding.** The receiver implements encrypted ALAC/AAC audio, H.264 mirroring with direct PPAPI hardware decoding/GLES2 presentation and TV-local HLS fallback, music metadata/artwork, URL video/audio playback controls and JPEG/PNG photo sharing/cache. [PR #27](https://github.com/MrHumanRebel/airtizen/pull/27) reports physical macOS mirroring and separate audio playback on Samsung QE49Q7CAM/Q7C, Tizen 3.0; synchronized A/V and other models are not established. NaCl-less browsers retain the tested MSE renderer. AirPlay 2 multiroom, slideshow pull sessions and DRM playback are unsupported. The WGT bundles the ARM NaCl receiver and codecs; no separate native service or PC relay is required. See [the physical evidence and regression boundaries](docs/DIRECT_VIDEO_VALIDATION.md).

## Development

Requirements: Linux, GCC/G++, CMake 3.19–3.x, Make, pkg-config, Python 3.12+, Node.js and curl. The build downloads a checksum-pinned minimal FFmpeg 7.1.5 dependency; cache it outside the checkout. The bundled fixed-point codec and crypto are compiled with `-fwrapv` under GCC/Clang so their intended wrapping arithmetic has defined compiler semantics. No sanitizer checks are disabled.

```bash
python3 -m pip install -r requirements-dev.txt
./scripts/build-local.sh
ctest --test-dir native/build --output-on-failure
python3 tests/test_release.py
python3 -m playwright install --with-deps chrome
export CHROMIUM_CHANNEL=chrome
python3 tests/test_gui.py
python3 tests/test_mirror_gui.py
python3 tests/test_share_gui.py
python3 tests/test_photo_gui.py
python3 tests/test_direct_video_gui.py
```

The CTest targets cover encrypted AAC-LC/AAC-ELD and lossless ALAC decoding, encrypted mirror transport, H.264 conversion/MP4 fragmentation, metadata, receiver callbacks and real-process protocol integration. The latter includes an independent X25519/Ed25519/AES pair-verify client, HTTP validation, reverse playback events, mDNS and repeated restarts. Browser tests exercise the actual native HTTP bridge, decoded mirroring frames, URL video with decoded audio, pause/seek/stop and remote navigation. Run these suites sequentially because they use the receiver's fixed ports. None proves compatibility with an Apple sender or Tizen TV.

Media tests require H.264/AAC support. CI explicitly selects branded Chrome: Playwright’s bundled Chromium may lack these codecs. Alternatively set `CHROMIUM_EXECUTABLE` to a codec-enabled system browser; it takes precedence over `CHROMIUM_CHANNEL`. Missing codecs fail a preflight check and do not skip playback assertions.

For manual development:

```bash
native/build/airtizen_runtime "AirTizen TV"
# In another terminal:
./scripts/check-runtime-status.sh
curl -fsS -X POST -H 'X-AirTizen-Control: 1' http://127.0.0.1:45110/stop
curl -fsS -X POST -H 'X-AirTizen-Control: 1' http://127.0.0.1:45110/start
```

Stop the manually launched runtime before integration tests; tests never kill someone else's service. Host audio is a test sink and produces no audible sound. Status reports `host_stub` rather than pretending audio was played. The control API accepts only its loopback Host and, when supplied, the opaque `null` Origin used by packaged web apps. The WGT creates a fresh 256-bit random control token at startup and passes it directly into the native embed. Status/media requests and POST controls require that token; image URLs carry generation-bound access plus the token. Preflight responses disclose no protected data. Host development retains the header-only test mode unless `AIRTIZEN_CONTROL_TOKEN` is set. See [control-channel authentication](docs/CONTROL_CHANNEL.md). Verify the actual WGT Origin on the TV before enabling additional origins.

The TV UI uses a lightweight "liquid glass" style designed for Tizen 3.0 GPUs: no backdrop blur, no CSS custom properties, and only transform/opacity animations. While a sender streams audio, a full-screen Now Playing view shows the artwork, an artwork-derived gradient, metadata, progress and codec badges. The top-left menu button (OK, Left or Red on the remote) opens an animated sidebar holding every control: Equalizer, Receiver start/stop, Settings, Diagnostics (developer mode only) and About. Arrows, OK and Back work without a mouse. Developer mode, discovery profile and equalizer preferences persist in local storage. The UI defaults to the experimental `uxplay-test` profile used successfully in PR #27; selecting Native remains supported. This changes negotiation metadata, not the implemented protocol set.

The 32-band graphic equalizer (20 Hz–20 kHz, ±12 dB) runs in the native PCM path in 64-bit floating point with TPDF dither. Iterative gain correction makes the combined response match each slider at its centre frequency. Disabled or flat settings are bit-exact. The UI sends settings to the authenticated control endpoint `POST /eq/<enabled>,<preamp>,<g0>,…,<g31>` (tenths of a dB).

Only one sender streams at a time. A new sender's session evicts the previous connection. A repeated audio SETUP on one connection, such as a track change, restarts the audio stream instead of disconnecting.

## Build and release

GitHub Actions validates native code, browser behavior and release tooling. It runs only on demand: start it manually (Actions → Run workflow on `main`, which publishes an **experimental prerelease**) or publish a GitHub release, which attaches the signed WGT and SHA-256 checksums to that release. Pushes and pull requests do not start a build; run the commands in Development locally instead. A failed build, failed test or invalid configured signing identity blocks the release. There is no unsigned fallback and no forced tag update.

The default build needs no signing secrets: it uses a stable public AirTizen community author and the SDK public distributor, like the Jellyfin sideload workflow. Optional private author and Samsung distributor identities are documented in [BUILD_GITHUB_ACTIONS.md](docs/BUILD_GITHUB_ACTIONS.md). `SIGNING-MODE.txt` identifies which mode produced the artifact. The workflow cross-compiles and validates the ARM NaCl receiver, packages it with the UI, and refuses to release a WGT without that module. Dependency sources and notices accompany the release.

For installation failure `118`, see [TV installation troubleshooting](docs/TV_INSTALL_TROUBLESHOOTING.md).

## Samsung TV deployment

The WGT contains `receiver/receiver.nmf` and the ARM `receiver_arm.nexe`. The UI obtains the TV LAN address, initializes the bundled receiver and reports loader failures in diagnostics. The native module supplies sockets, multicast discovery and PPAPI PCM output. See [the single-WGT implementation and build instructions](docs/SINGLE_WGT_RUNTIME.md).

Sideloading requires Samsung TV Developer Mode. If the public SDK distributor is rejected, re-sign using an authorized Samsung distributor certificate. Consumer mode alone does not provide the sideload installation path. No native TPK or companion PC is required by this package.

The complete receiver, hardware video, audible output and fallback behavior must still be tested on UE65MU6100. Independent audio and video playback do not yet establish synchronized screen sharing. Keep releases experimental until the device acceptance matrix passes.

See [production readiness and research](docs/PRODUCTION_READINESS.md) for evidence, outstanding work and the physical-device acceptance matrix. No signing credentials belong in source or chat.

## Layout

- `app/`: ES5 web UI and developer diagnostics.
- `native/`: receiver, control API, mDNS and Tizen audio boundary.
- `third_party/AirPlayServerLib/`: bundled legacy receiver/codec/crypto sources.
- `tests/`: native, protocol, browser and packaging regression tests.
- `scripts/`: build, versioning, staging and signed-package validation.

The logo source is `app/assets/airtizen-logo.svg`; launcher icons are rasterized from it. Third-party code has separate licensing obligations; see [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md).
