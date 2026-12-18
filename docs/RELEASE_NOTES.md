AirTizen 2.3.7: single-WGT AirPlay receiver for Samsung Tizen 3.0 TVs.
Installation: see the README's Installation section.

2.3.7:
- Prev / play-pause / next appear only when the phone offers remote
  control (DACP). Current iPhones do not, so the buttons stay hidden.
- Diagnostics no longer fill up with /feedback keep-alive lines.
- Menu panels over Now Playing are darker, so text stays readable.

2.3.6:
- While music plays, the menu and panels are see-through glass over the
  artwork backdrop instead of a purple panel.
- The wave progress bar is a static sine wave revealed as playback
  advances (no rolling).
- Remote control: the sender's DACP port is looked up with both an SRV
  and a PTR query, retried for 3 s; requests carry the sender's host and
  port. Every step (available, port found, connect/reply errors) is
  written to Diagnostics to pin down senders that ignore DACP.

2.3.5 (changes since 2.3.3):
- TV remote controls the phone: Now Playing has previous / play-pause /
  next buttons, and the remote's media keys work too. Commands go to the
  sender's DACP service (found over mDNS) with its Active-Remote token.
  Shown only when the sender provides remote control.
- Volume indicator: changing the volume on the phone shows a short,
  animated level pill at the top of the screen.
- The screen saver is held off while music, video or mirroring plays.
- Rename the receiver in Settings; the name is saved and used at every
  start (stop/start keeps it).
- Status is pushed by the receiver when something changes instead of
  being polled over HTTP (heartbeat every 2 s; HTTP polling resumes if
  the push channel stops).
- Mirroring: one reused receive buffer, in-place decryption with 16-byte
  keystream blocks, and fallback fMP4 fragments built only when the
  fallback player is needed (from the frames since the last keyframe).
  Audio packets reuse one decrypt buffer. Hidden backdrop layers leave
  the GPU.
- Lighter on weak TVs: one shared, log-free status poll (`/status?lite=1`)
  instead of two independent full ones; the native log ring is fetched
  only while Diagnostics is open. Decorative loops (logo float, status
  ring) stop after a few cycles and never run while hidden. The audio
  receive thread wakes 10x less often when idle.
- Audio: the AES key schedule is expanded once per session instead of
  per packet, and stereo PCM moves through the output queue in block
  copies. Diagnostics text is built only while its panel is open.
- Wave progress bar: the played part is an animated sine wave, the rest a
  thin line, all on compositor transforms.
- Mirroring on slow decoders (Tizen 4.0): the start-up keyframe is kept
  until the decoder is ready, so mirroring no longer stays blank
  (contributed by BenjmaaY).
- YouTube video over AirPlay. The receiver now advertises AirPlay video
  and HTTP Live Streaming (feature bits 0 and 4); before, the YouTube app
  only sent audio. The app's "mlhls" playlists are requested from the
  iPhone over the reverse channel (FCUP), filtered to H.264 up to 1080p
  with one audio track, rewritten to local URLs and played by the TV's
  native HLS player; segments come straight from YouTube's servers.
  Start position, pause, seek and stop are supported.

2.3.3:
- Motion: staggered entrances for Home and Now Playing, artwork crossfade
  and text re-entry on track changes, animated "Playing" indicator,
  cascading sidebar items, a live-status ring, OK-press feedback and
  equalizer knobs that glide between values and presets. Everything is
  transform/opacity on small layers and pauses during mirroring, video
  and photos.
- A single slow status poll no longer flashes the screen back to Home.
- Launcher icon: full-bleed opaque tile (the TV draws its own tile
  shape). The TV menu caches app icons; if the old one remains after the
  upgrade, uninstall AirTizen, unplug the TV for 30 seconds and install
  again.

2.3.2:
- Smooth Now Playing progress bar: one GPU transition to the end of the
  track instead of per-second steps. It re-syncs only on play/pause or a
  real position change (seek, new track), so it never jumps back.
- Time labels change exactly on the second and use fixed-width digits.

2.3.1 fixes:
- Next/previous track no longer drops the iPhone. The RTSP parser closed
  the connection on AirPlay 2 session methods (FLUSHBUFFERED,
  SETRATEANCHORTIME, SETPEERS, SETPEERSX, SETMAGICCOOKIE); they are now
  understood and acknowledged. Unsupported requests answer 404/501 without
  disconnecting. An audio stream can be set up again after a full TEARDOWN
  on the same connection, a new session from the same device no longer
  closes its other connection, and a restarted RTP sequence resynchronizes
  instead of staying silent.
- The TV menu shows the new AirTizen icon: the launcher icon moved to a new
  file name so upgrades refresh the cached icon.


New TV interface: a lightweight "liquid glass" design built for Tizen 3.0
GPUs (no backdrop blur; only transform/opacity animations). A full-screen
Now Playing view shows large artwork, a gradient taken from the artwork,
track/artist/album, interpolated progress and codec badges. Every control,
including developer diagnostics, lives in an animated sidebar opened from
the top-left menu button (OK, Left or Red on the remote). New AirTizen logo
and launcher icons.

Audio: a 32-band graphic equalizer (20 Hz–20 kHz, ±12 dB, 0.5 dB steps,
presets, automatic headroom) runs in the native PCM path in 64-bit floating
point with TPDF dither and gain correction so each band lands on its slider
value. Disabled or flat settings are bit-exact with the previous output.
Settings are saved on the TV and re-applied whenever the receiver starts.

Mirroring latency/quality: the SPS sent to the hardware decoder now declares
zero picture reordering (VUI bitstream_restriction), so the decoder can output
each picture immediately instead of filling its reorder buffer. Decoded pixels
are unchanged. The receiver advertises 60 fps. A decoder stall drops the
backlog and resumes at the next IDR instead of switching to the high-latency
HLS fallback.

Remote control: arrow keys, OK and Back drive every screen; focus recovers if
it is lost; OK on an EQ band resets it to 0 dB. Pointer hover moves the same
focus highlight, and EQ bands can be dragged with a mouse.

Sessions: a repeated audio SETUP (for example on a manual track change or
skip) restarts the audio stream instead of rejecting the request and dropping
the sender. Only one sender streams at a time: a new device's session takes
over and the previous sender's connection is closed cleanly.

Preserves PR #27's direct PPAPI hardware H.264 decoder, GLES2 rendering,
TV-local HLS fallback and mirror transport reconnection. That contributor
verified 1728×1080 macOS mirroring and separate audio on QE49Q7CAM/Q7C.
The reported 178.327 ms average is a TV-side presentation sample, not
end-to-end latency or a guarantee. A/V synchronization was not measured.

Fixes the merged GUI test's stale Native-default assumption while retaining
the working `uxplay-test` default and saved profile selection. Restores
photo/URL-sharing handling during direct playback and MSE mirroring in
NaCl-less browsers. HLS stops on stream end, clears stale callbacks and
uses generation-bound initialization URLs. Host HLS no longer emits empty
authentication queries. Diagnostics show playback mode/presentation metrics.
Regression coverage includes real decoded media and authenticated HLS routes;
the simulated PPAPI message test does not execute a Samsung GPU.
Complete-package signature verification now supports up to 256 file/property
references without disabling XMLDSig secure validation or weakening key policy.

The WGT contains the web UI and statically linked ARM NaCl receiver/codecs.
No native service TPK, codec download or PC relay is required. The TV supplies
its built-in NaCl/PPAPI/media platform. Corresponding sources and license
notices accompany the package. Device-wide production acceptance remains
outstanding; AirPlay 2 multiroom, slideshow pull and DRM are unsupported.

The default package uses the public community author and SDK distributor for
sideloading. See SIGNING-MODE.txt and SHA256SUMS. Developer Mode is required;
firmware may require re-signing with its authorized Samsung distributor.
Keep the existing author identity for upgrades. See
`docs/DIRECT_VIDEO_VALIDATION.md` for evidence and the next device checks.
