# Vandal Hearts Vita

Vandal Hearts Vita is a native PS Vita port of the USA PlayStation release of Konami's tactical RPG. It runs recompiled game code with Vita graphics, audio and input backends. It builds on [HalmyLyseas's Vandal Hearts PC port](https://github.com/HalmyLyseas/VandalHearts-PcPort) and [shao113's matching decompilation](https://github.com/shao113/vh).

## v0.1.0 Beta

The first standalone beta has been tested on a physical Vita. Visit the [v0.1.0 Beta release](https://github.com/BabaHalwa/VandalHearts-Vita/releases/tag/v0.1.0-beta) for downloads.

### Downloads

| File | Description |
| --- | --- |
| [VandalHearts.vpk](https://github.com/BabaHalwa/VandalHearts-Vita/releases/download/v0.1.0-beta/VandalHearts.vpk) | Standalone PS Vita installer |
| [VandalHearts-FMV-Converter.zip](https://github.com/BabaHalwa/VandalHearts-Vita/releases/download/v0.1.0-beta/VandalHearts-FMV-Converter.zip) | Optional portable Windows x64 movie converter |
| [Port source kit](https://github.com/BabaHalwa/VandalHearts-Vita/releases/download/v0.1.0-beta/VandalHearts-Vita-v0.1.0-beta-port-sources.zip) | Reviewed port sources and build tools |
| [SHA256SUMS.txt](https://github.com/BabaHalwa/VandalHearts-Vita/releases/download/v0.1.0-beta/SHA256SUMS.txt) | SHA-256 checksums for all three packages |

You must supply your own legally obtained USA game disc image and compatible BIOS font data.

- Direct GXM hardware rendering at 640×480 in 4:3, or genuine 854×480 widescreen that shows more of the battlefield with original proportions.
- PS1-compatible transparency and blending, faster dense transformation effects, and exact sampling for dialogue portraits.
- Multicore audio and rendering preparation, with optional fourth-core support.
- Optional hardware H.264 cinematics with automatic fallback to original MDEC playback.
- Persistent in-game settings and Battery Saver, Performance, Maximum and System-managed clock profiles.
- Runtime reconstruction from the original game disc, external BIOS font loading and an on-screen retry option when files are missing or invalid.

Ordinary gameplay targets the original 30 FPS cadence. Heavy effects can slow it down. The experimental 60 FPS work is outside this beta.

## Install on Vita

The standalone install needs no compiler, Python, WSL or VitaSDK.

1. Use VitaShell on a homebrew-enabled Vita to install [VandalHearts.vpk](https://github.com/BabaHalwa/VandalHearts-Vita/releases/download/v0.1.0-beta/VandalHearts.vpk) (title ID `VHRT00035`).
2. Copy your legally obtained US Vandal Hearts raw BIN (2352-byte sectors, `SLUS-00447`) and compatible BIOS font input as shown below. A compatible `KROMDAT.BIN` can replace `scph5501.bin` in the same directory.
3. Launch **Vandal Hearts**. If setup flags a file, correct it in VitaShell and choose **Circle** to retry when the app resumes, or relaunch. **Cross** exits setup.
4. Press **START+SELECT** during gameplay to open settings. The app generates `vandalhearts.ini` when needed. Existing preferences survive an upgrade, and **Reset settings** restores the beta defaults.

```text
ux0:data/vandalhearts/
├── game/
│   └── Vandal Hearts (USA).bin
├── scph5501.bin
├── movies/                  # optional
└── vandalhearts.ini          # generated automatically
```

### Optional hardware movies

Original movies play directly from the BIN using MDEC, with no conversions required. The Windows x64 [FMV converter](docs/releases/vita-public-beta/CONVERTER.md) extracts the 16 movies from your BIN and verifies the resulting 320×240, 15 FPS MP4 files locally. Download the [portable converter](https://github.com/BabaHalwa/VandalHearts-Vita/releases/download/v0.1.0-beta/VandalHearts-FMV-Converter.zip), unzip it, open the EXE, select the BIN and an output location, then copy the generated `movies` folder to `ux0:data/vandalhearts/`. The portable build needs no terminal or Python installation. The source kit includes the converter and its build recipes. You can also use the [Python CLI](platform/pc/tools/hdpack/vh_vita_movies.py) with FFmpeg and FFprobe supporting PSX STR and libx264.

Keep generated movies private. The game still reads the original XA audio from your BIN and falls back to MDEC when a replacement is missing or playback fails.

### Performance and compatibility

Start with **Performance**, the default 444 MHz CPU profile. **Battery Saver** requests 333 MHz, **Maximum** requests 500 MHz when compatible system support allows it and falls back to 444 MHz, and **System-managed** leaves clock control to the system or your external profile. CAPUnlocker is optional and enables fourth-core operation where available. The port falls back to standard multicore operation. An overclocking plugin is optional.

The [settings reference](docs/releases/vita-beta-settings.md) lists the controls and defaults. Shader compilation can use `ur0:data/libshacccg.suprx` when available. The renderer can fall back to software. Some scenes keep the original 4:3 presentation, heavy transformation effects remain demanding, and not every campaign scenario has been independently tested. Back up saves and the INI before switching builds.

## Build locally

Use Linux or WSL with Git, Python 3, CMake, Ninja, a host C compiler and [VitaSDK](https://vitasdk.org/) with SDL2 and OpenAL. Supply a local Git checkout you are entitled to use containing the [pinned PC-port revision](https://github.com/HalmyLyseas/VandalHearts-PcPort/commit/14552fffa0e0b47e02b57592e274fc6e7a649923). Use a fresh work directory outside both source trees. The script uses the local checkout and verifies the source revisions. The disc and BIOS are used at runtime.

```sh
export VITASDK=/path/to/vitasdk
python3 tools/build_public_beta_local.py --game-source /path/to/pc-port --work /path/to/new-build
```

Install `build/VandalHearts.vpk` from that work directory for private use. The local build uses replaceable LiveArea placeholders. See the [beta release notes](docs/releases/vita-public-beta/RELEASE-NOTES.md).

## Credits, licensing and reports

Konami created Vandal Hearts. The original port work is covered by [GPL-2.0](LICENSE) within the scope of the [upstream notice](NOTICE). See [credits](CREDITS) for the upstream project and [Vita credits](docs/vita-credits.md) for libraries and implementation references. This is an unofficial, non-commercial fan project, not affiliated with or endorsed by Konami or Sony. The GPL grant does not cover the underlying decompiled game code or original game material. Redistribution permissions for the combined executable and customized LiveArea artwork, and the bundled Microsoft runtime terms for the converter, remain unresolved. See the [publication review](docs/releases/vita-public-beta/PUBLICATION.md) for the original audit and licensing considerations. The reviewed port source kit is not complete corresponding source for the combined executable. Original disc images, BIOS data and converted cinematics are not included.

Report reproducible problems on [GitHub Issues](https://github.com/BabaHalwa/VandalHearts-Vita/issues). Include the tag, Vita model, relevant settings, and the scene and steps needed to reproduce the issue. Share only relevant log excerpts after removing personal details. Keep original game and BIOS files, generated movies, saves and captures private.
