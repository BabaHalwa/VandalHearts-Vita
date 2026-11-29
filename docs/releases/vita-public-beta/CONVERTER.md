# Vandal Hearts FMV Converter for Windows

The beta includes the converter source and build recipes. The tested portable ZIP remains private pending verification of its Microsoft runtime redistribution terms. The portable build instructions below apply when an approved build is available.

1. Extract **VandalHearts-FMV-Converter.zip** and keep its folders together. Open **VandalHearts-FMV-Converter.exe**.
2. Select your original USA Vandal Hearts raw BIN and an output location. Choose **Convert movies**.
3. When all 16 files are verified, copy the resulting **movies** folder to `ux0:data/vandalhearts/` on your Vita. Use **Retry / verify** after an error. The converter keeps files that pass verification and recreates failed or missing files.

The Windows x64 build is portable and works offline. The app validates the USA boot executable and the 16 disc extents, then invokes local FFmpeg and FFprobe executables. The original disc stays where you selected it. The converter never uploads data. A verified MP4 contains one 320×240 H.264 Constrained Baseline Level 3.0 stream at 15 FPS, limited-range YUV420, with original STR frame count, exact duration and a zero-based timeline. The Vita plays the original XA audio from the disc.

Hardware playback is optional. The Vita uses original MDEC when a replacement is absent or fails. Linux or advanced users can still run `vh_vita_movies.py` with their own FFmpeg and FFprobe builds that support the PSX STR demuxer and libx264.

## Source and licenses

The ZIP includes the Python conversion pipeline, GUI, the Windows packaging recipe, and corresponding sources for the bundled FFmpeg and x264 executables with the build recipe and configuration. The GUI invokes these separate executables. Source distributions, notices and license texts are under **source** and **licenses**. The Windows runtime is CPython 3.13.3 with Tcl/Tk, packaged with PyInstaller 6.17.0. The source archives contain no original game input or converted movies.
