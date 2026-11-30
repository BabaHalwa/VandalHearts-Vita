# Vandal Hearts Vita v0.2.0

## Install or upgrade

1. Back up `ux0:data/vandalhearts/`, including your saves and `vandalhearts.ini`.
2. Install `VandalHearts.vpk` with VitaShell on a homebrew-enabled Vita. Its title ID is `VHRT00035`, the same as v0.1.0 Beta. The update uses the existing data directory.
3. Supply your own raw USA Vandal Hearts BIN (`SLUS-00447`, 2,352-byte sectors) and a compatible BIOS font input. The game reconstructs its data at startup.
4. Launch **Vandal Hearts**. If setup reports a missing or invalid file, correct the file and press **Circle** to retry, or **Cross** to quit.

```text
ux0:data/vandalhearts/
  game/Vandal Hearts (USA).bin
  scph5501.bin                 # or compatible KROMDAT.BIN
  movies/                      # optional converted movies
  vandalhearts.ini             # existing preferences or optional defaults
```

## Controls and performance

- Press **START+SELECT** during gameplay for settings. The right stick controls the camera. Press **START** or confirm to skip the opening Vita port credit.
- In battle, tap the upper-right dot and select **OFF**, **2×** or **3×**. Speed starts OFF on launch. With the controller’s mapped buttons, **R2** enables the configured speed and **L2** turns it off. The selection carries across player and enemy turns, suspends for incompatible scenes and resumes when eligible. Disable the dot with `VH_FF_TOUCH=0`.
- **Performance** uses original-resolution widescreen and adaptive 60 FPS. Compatible motion can receive an intermediate frame. Presentation falls back to the original cadence when needed. **Quality** uses HD at original cadence. Both presets support 4:3. Changes to presentation presets take effect after restart.
- The default **Performance** clock profile requests 444 MHz. Standard multicore operation works without CAPUnlocker. When available, CAPUnlocker enables use of the fourth core. Some UI and scene transitions use 4:3, and dense effects may run at original cadence. FMVs keep their original cadence.

## Configuration

The [recommended INI](../../../platform/pc/packaging/vita-beta/vandalhearts-v0.2.0.ini) lists supported release settings and defaults. Existing compatible values stay in effect. A Beta INI without `VH_FPS_MODE` starts in Performance, which takes precedence over the older GXM and widescreen scale keys. Select Quality to restore HD or use `VH_FPS_MODE=manual` for individual resolution and FPS settings. The compatibility alias `adaptive` behaves like Performance. **Reset settings** restores the release defaults.

## Optional hardware movies

Extract the Windows x64 converter, keep its folders together, and run `VandalHearts-FMV-Converter.exe`. Choose your US BIN and an output folder. Copy the verified `movies` folder to the Vita data directory. The converter works locally and produces 16 MP4s at 320×240 and 15 FPS. Original XA audio comes from the disc. Missing or invalid MP4s fall back to the original MDEC movies. The same converter works with v0.1.0 Beta and v0.2.0. See the [converter guide](../vita-public-beta/CONVERTER.md).

## Build locally

Use Linux or WSL, Git, Python 3, CMake, Ninja, a host C compiler, and VitaSDK with SDL2 and OpenAL Soft. Supply a local Git checkout containing upstream revision `14552fffa0e0b47e02b57592e274fc6e7a649923`. The assembler verifies source hashes and applies the port deltas in a fresh directory outside both checkouts. Compilation uses no disc or BIOS.

```sh
export VITASDK=/path/to/vitasdk
python3 tools/build_public_beta_local.py --game-source /path/to/pc-port --work /path/to/new-build
```

The builder converts the authorized credit MP3 to 16-bit PCM using libsndfile with MP3 support and includes it by default. To convert it directly, run:

```sh
python3 tools/convert_vita_credit.py platform/pc/packaging/vita-beta/card_2.mp3 card.wav
```

The VPK is at `build/VandalHearts.vpk` inside the work directory. The kit generates placeholder LiveArea art. For a local build with approved artwork, pass `--livearea /path/to/art` containing `icon0.png`, `pic0.png`, `bg.png`, `bg0.png`, `startup.png` and `template.xml`.

## Troubleshooting

- On setup errors, check the region, raw BIN format, filenames and BIOS font input first.
- If performance varies during a busy scene, try the Performance graphics preset. With `VH_FPS_DIAG=1`, the log reports distinct midpoint presents and the reasons for fallback. The optional regular FPS display counts display presents, which can include repeats.
- If converted movies fall back to MDEC, check `VH_VITA_H264=1` and use the converter’s **Retry / verify** action. If GXM is unavailable, the port can fall back to software rendering.
- Include your Vita model, configuration and reproducible steps in bug reports. Share relevant log excerpts and keep your disc, BIOS, converted movies and saves private.

## Credits

Original game by Konami / KCET. Original decompilation by shao113. PC port by HalmyLyseas. Vita port and enhancements by BabaHalwa. See the [upstream acknowledgements](../../../CREDITS) and the [port-source and publication scope](PUBLICATION.md).
