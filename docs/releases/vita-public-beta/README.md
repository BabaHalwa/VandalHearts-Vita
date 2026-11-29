# Install Vandal Hearts Vita v0.1.0 Beta


The standalone VPK and portable converter need no compiler, Python, WSL or VitaSDK.

1. Copy [VandalHearts.vpk](https://github.com/BabaHalwa/VandalHearts-Vita/releases/download/v0.1.0-beta/VandalHearts.vpk) to your Vita and install it with VitaShell. The title ID is `VHRT00035`.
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

Original movies play directly from the BIN using MDEC. For optional hardware playback:

1. Extract [VandalHearts-FMV-Converter.zip](https://github.com/BabaHalwa/VandalHearts-Vita/releases/download/v0.1.0-beta/VandalHearts-FMV-Converter.zip) on Windows x64, keeping its folders together, and run **VandalHearts-FMV-Converter.exe**.
2. Select your USA BIN and an output folder, then choose **Convert movies**. If conversion is interrupted or a file fails, choose **Retry / verify**.
3. Copy the verified `movies` folder to `ux0:data/vandalhearts/`. The converter runs locally and generates 16 MP4s at 320×240 and 15 FPS.

See the [converter guide](CONVERTER.md) for details. The [Python CLI](../../../platform/pc/tools/hdpack/vh_vita_movies.py) is also available for users with FFmpeg and FFprobe that support PSX STR and libx264.

Keep generated movies private. The game still reads the original XA audio from your BIN and falls back to MDEC when a replacement is missing or playback fails.

### Performance and compatibility

Start with **Performance**, the default 444 MHz CPU profile. **Battery Saver** requests 333 MHz, **Maximum** requests 500 MHz when compatible system support allows it and falls back to 444 MHz, and **System-managed** leaves clock control to the system or your external profile. CAPUnlocker is optional and enables fourth-core operation where available. The port falls back to standard multicore operation. An overclocking plugin is optional.

The [settings reference](../vita-beta-settings.md) lists the controls and defaults. Shader compilation can use `ur0:data/libshacccg.suprx` when available. The renderer can fall back to software. Some scenes keep the original 4:3 presentation, heavy transformation effects remain demanding, and not every campaign scenario has been independently tested. Back up saves and the INI before switching builds.
