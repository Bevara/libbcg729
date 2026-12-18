# libbcg729
This filter decodes ITU-T G.729 Annex A/B speech using bcg729, to 16-bit mono at 8 kHz. It reads raw 10-octet frames (.g729) and the ITU-T serial bitstream (.bit), which also carries Annex B silence frames and frame erasures.

> **Licence.** bcg729 is GPL-3.0-or-later (its authors also sell a commercial
> licence, not used here), so this accessor as a whole is distributed under the
> GPL, version 3 or later — not under the LGPL of most accessors. See
> [LICENCE](LICENCE).

## Formats

Both forms are headerless, 8 kbit/s, 8 kHz mono; the filter tells them apart
from the data, not from the extension.

- **Raw G.729** (`.g729`): 10-octet frames back to back, as ffmpeg's `g729`
  muxer and Asterisk write them. Nothing delimits frames, so a raw file cannot
  hold the 2-octet SID frames of Annex B: it is G.729/G.729A with DTX off.
- **ITU-T serial bitstream** (`.bit`): per frame a sync word (`0x6B21`, or
  `0x6B20` for a bad frame), a bit count (80 speech, 15 or 16 SID, 0
  untransmitted), then one 16-bit little-endian word per bit (`0x0081` for 1,
  `0x007F` for 0, 0 for an erased bit). This is the form of the ITU test
  vectors and of ffmpeg's `bit` muxer, and the one that carries Annex B
  (voice activity detection, discontinuous transmission, comfort noise) and
  frame erasures, which bcg729 conceals.

Not covered: G.729 Annex D (6.4 kbit/s) and Annex E (11.8 kbit/s), which
bcg729 does not implement — serial frames of those sizes are decoded as erased
frames, with a warning — and G.729 inside WAV or RTP captures.

## What was measured

- The bcg729 test-pattern archive (v1.1.2, built from the ITU-T G.729A and
  G.729B test vectors: `algthm`, `erasure`, `fixed`, `lsp`, `overflow`,
  `parity`, `pitch`, `speech`, `tame`, `test` and the six Annex B sequences),
  rewritten as `.bit` files and decoded through the player: 16 of 16
  identical, sample for sample, to the expected outputs — 12 333 frames,
  erasures and comfort noise included.
- The player's test signals (raw Annex A, and Annex B with SID and
  untransmitted frames): identical to bcg729 built natively.
- A raw file remuxed to `.bit` by ffmpeg's `bit` muxer decodes to the same
  samples as the raw file.
- Against ffmpeg's G.729 decoder, which implements the main body rather than
  Annex A and is therefore not bit-exact with it by design: 20.9 dB SNR, no
  offset. ffmpeg cannot read Annex B serial files with SID frames: its `bit`
  demuxer reads whole octets and loses sync on the 15-bit frames.

## Requirements

[CMake](https://cmake.org/) is used as a build system. To install it, follow
[Debian build instructions](developing_in_debian.md).

[Emscripten SDK](https://emscripten.org/) is required for building
WebAssembly artifacts. To install it, follow the
[Download and Install](https://emscripten.org/docs/getting_started/downloads.html)
guide:

```bash
cd $OPT

# Get the emsdk repo.
git clone https://github.com/emscripten-core/emsdk.git

# Enter that directory.
cd emsdk

# Download and install the latest SDK tools.
./emsdk install latest

# Make the "latest" SDK "active" for the current user. (writes ~/.emscripten file)
./emsdk activate latest
```

## Building the accessor

```bash
# Setup EMSDK and other environment variables. In practice EMSDK is set to be
# $OPT/emsdk.
source $OPT/emsdk/emsdk_env.sh

# Assuming you are in the root level of the cloned repo :
emcmake cmake .
emmake make
```

Once built, you can use and distribute libbcg729_1.wasm with your universal tags.

## Documentation

For more details, please visit our documentation at https://bevara.com/documentation/develop/.
