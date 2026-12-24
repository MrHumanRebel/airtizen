# Third-party notices

The bundled `third_party/AirPlayServerLib` came from a user-provided reference archive. Its precise upstream revision/provenance is not established. Preserve every existing copyright and license header.

The top-level MIT license applies to original AirTizen work; it does not relicense bundled components. In particular:

| Component | License evidence in this checkout |
| --- | --- |
| RAOP and plist sources | LGPL 2.1 or later headers in `lib/raop.c`, `lib/plist/plist.c` and related files |
| PlayFair | GPLv3 text at `third_party/AirPlayServerLib/lib/playfair/LICENSE.md` |
| FDK AAC | Fraunhofer FDK AAC license at `third_party/AirPlayServerLib/lib/fdk-aac/NOTICE` |
| axTLS crypto | BSD-style terms in `third_party/AirPlayServerLib/lib/crypto/crypto.h` and related files |
| curve25519-donna | BSD-style terms in `third_party/AirPlayServerLib/lib/curve25519/curve25519-donna.c` |
| Mbed TLS 3.6.8 | Apache-2.0 (chosen of Apache-2.0 OR GPL-2.0-or-later) at `third_party/mbedtls/LICENSE`; library and headers only, for the phone remote's HTTPS |

This is an initial inventory, not a completed licensing/provenance audit. The combined native binary must not be described as MIT-only. Resolve redistribution compatibility and include the required complete notices, corresponding source and build material for native binary distribution. No UxPlay or Moonlight implementation was imported as part of the research.

## Legacy RAOP challenge interoperability data

`native/ports/airport_key.h` contains the publicly documented AirPort RSA
interoperability key from [Shairplay's `airport.key` at
096b61ad14c90169f438e690d096e3fcf87e504e](https://github.com/juhovh/shairplay/blob/096b61ad14c90169f438e690d096e3fcf87e504e/airport.key).
The upstream data file SHA-256 is
`7cec0bf8683f595f534f6cf2636b162aec7f006324eccdf17669bbc3583f82db`.
The same published key is used by Shairport Sync. It is protocol compatibility
data, not an installation secret, proof of device trust or an Ed25519 pairing
identity. AirTizen's new handler uses the existing bundled LGPL `rsakey` and
BSD-style axTLS arithmetic implementation; no new crypto library is downloaded
or linked. `tests/fixtures/airport-public.pem` contains only its public key for
independent verification of the response's RSA block.

## Downloaded media dependency

The GLES2 presentation in `native/nacl/video_host.h` follows the Chromium
Pepper 47 `examples/api/video_decode/video_decode.cc` example, copyright
2014 The Chromium Authors. Its BSD redistribution terms are reproduced in
`native/nacl/LICENSE.chromium` and included in the WGT as
`licenses/Chromium-video-decode.txt`. The pinned Samsung SDK contains the
reference example; the release's NaCl runtime archive includes its library
sources, public headers and SDK notices.

`scripts/build-media-deps.sh` builds a minimal static FFmpeg 7.1.5 dependency from the official FFmpeg repository, commit `3a0867c2bfda4a4d4309ca1a8cbdc6175e67f587`. The codeload archive SHA-256 is `83220fe0807da10df19714176f02ec3d3812ef0e055f69e940d01b3ad1379cdb`. It enables AAC/ALAC/FLAC/H.264 decoding, AC-3/E-AC-3/DTS encoding, H.264/FLAC parsing and MP4 muxing, without GPL/nonfree configuration flags. One entry of the DTS encoder's channel table (`channel_reorder_lfe`, `dcaenc.h`) is corrected in the built library by `scripts/patch-ffmpeg-dts-lfe.py`. FFmpeg's applicable LGPL notices and source are in the downloaded source tree (`COPYING.LGPLv2.1`, `LICENSE.md` and individual headers).

Before distributing a statically linked native binary, provide the corresponding dependency source, build configuration, notices and any object/relinking material required by the applicable licenses. This build script is reproducibility evidence, not a completed redistribution compliance assessment. The receiver is now distributed inside the WGT; FDK is used only by host encoder tests, not linked into the NaCl module. The workflow includes GPLv3, FFmpeg and Samsung NaCl notices in the WGT and publishes receiver, FFmpeg and NaCl runtime source archives with build scripts. The combined binary includes GPLv3 PlayFair; the repository MIT license does not cover the entire binary. Donor provenance and a complete redistribution audit remain outstanding.

## Mbed TLS

`third_party/mbedtls` is Mbed TLS 3.6.8 (commit `82e69999f91126589a28b70dd75b69fbcabe2711`), library sources and headers only, unmodified. Mbed TLS is dual-licensed Apache-2.0 OR GPL-2.0-or-later; AirTizen uses it under Apache-2.0. The licence text is `third_party/mbedtls/LICENSE`, included in the WGT as `licenses/MbedTLS.txt`. AirTizen's build configuration is `native/mbedtls/airtizen_mbedtls_config.h`. It serves only the phone remote's HTTPS.

## Jost

The amplifier's lettering (Analog VU) is Jost, copyright 2020 The Jost Project Authors, under the SIL Open Font License 1.1: one weight (390), ASCII only, embedded in `app/css/app.css`. The licence text is `third_party/jost/OFL.txt`, included in the WGT as `licenses/Jost.txt`.

## Trademarks and codecs

Dolby, Dolby Digital and the double-D symbol are trademarks of Dolby Laboratories Licensing Corporation; DTS is a trademark of DTS, Inc. AirTizen is not licensed or certified by either. Its AC-3, E-AC-3 and DTS bitstreams are produced by FFmpeg's LGPL encoders listed above; the format names are used only to describe what the external decoder receives. Other trademarks are listed at the end of the README.
