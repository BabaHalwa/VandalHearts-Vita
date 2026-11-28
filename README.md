# Vandal Hearts for PS Vita · GXM Fast source kit

This is the native PS Vita porting layer for the USA PlayStation release of
Vandal Hearts. GXM Fast (`VHRT00019`) renders at 320×240 with Mode C
scheduling, fixed-point affine UV setup, PS1 semi-transparency and ordered
software fallback. It retains the optimized SPU mixer, asynchronous
diagnostics, optional hardware H.264 playback, controls and game timing.

This kit requires a **separately supplied pinned PC-port source tree** in
addition to your own USA disc and PS1 BIOS font input. The matching
decompilation is outside the upstream GPL grant, and ordinary disc and BIOS
dumps contain machine code and data. There is no generator here for the
decompiled C source. The kit contains local extraction tools and the audited
port source. See [publication scope](docs/publication.md).

## Build and install locally

Use Linux or WSL with Git, Python 3, CMake, Ninja, a host C compiler and
[VitaSDK](https://vitasdk.org/) with SDL2 (Vita GXM) and OpenAL. Supply:

- A local copy you are entitled to use of the
  [PC-port source tree](https://github.com/HalmyLyseas/VandalHearts-PcPort/commit/14552fffa0e0b47e02b57592e274fc6e7a649923)
  at commit `14552fffa0e0b47e02b57592e274fc6e7a649923`. The helper reads the
  required files at that revision and applies the Vita-specific edits. It
  does not fetch a repository or copy its history.
- Your raw 2352-byte-sector USA disc BIN.
- Your PS1 BIOS dump or compatible `KROMDAT.BIN`.

From a Git checkout of this kit, run:

```sh
export VITASDK=/path/to/vitasdk
python3 tools/build_local.py \
  --game-source /path/to/your/pc-port-source \
  --disc '/path/to/your/Vandal Hearts (USA).bin' \
  --krom /path/to/your/ps1-bios.bin \
  --work "$HOME/vandal-hearts-vita-build"
```

Use a new work directory outside both checkouts. The helper extracts and
validates `SLUS_004.47`, stages the required source, and builds the package
from deterministically generated game and font data. The result is
`build/VandalHearts-GXM-Fast.vpk` under the work directory. All staged source,
extracted data, and the playable VPK are for local use. Keep them private.

1. Install the resulting VPK using VitaShell on a homebrew-enabled Vita.
2. Copy your raw USA BIN to `ux0:data/vandalhearts/game/Vandal Hearts (USA).bin`.
3. Launch **Vandal Hearts GXM Fast**. Shader compilation uses
   `ur0:data/libshacccg.suprx` when available. The renderer can fall back to software.

D-pad or left stick moves the cursor. The right stick controls the camera.
Circle confirms and Cross cancels in gameplay. L/R cycle units in battle.
Start skips a movie. Select+Start opens the options overlay. **GXM SCHEDULE**
switches between A and C and saves the choice. Diagnostic logs and settings
live under `ux0:data/vandalhearts/`. See [optional H.264 movies](docs/vita-h264.md).

## Validation and hardware status

The **original GXM Fast build** was tested on a physical Vita 1000. Ordinary
gameplay has run near 30 FPS at stock clocks, with slowdowns during dense
transformation and spell effects. A separate 360-draw hardware replay of the
opening transformation measured 81.624 ms median in Mode A and 46.864 ms in
Mode C, a 42.6% reduction in renderer time for that workload. Both schedules
agreed on every hardware verification draw and differed from the exact
software reference on 66 draws.

The **reconstructed source-kit build** passed VitaSDK cross-compilation,
VPK integrity checks, and desktop tests for GPU ordering, transparency, audio,
and software replay. It has yet to be tested on physical Vita hardware.
Broader compatibility and pixel accuracy remain under investigation.

See [credits](CREDITS), the [upstream notice](NOTICE), and the [GPL-2.0 text](LICENSE).
The kit contains no original game files, BIOS, converted movies, private captures,
or prebuilt playable package.
