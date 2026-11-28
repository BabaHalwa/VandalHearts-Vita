# Local Vita H.264 movies

With the local GXM Fast build, optionally generate replacements from your own
USA BIN using FFmpeg with the `psxstr` demuxer and `libx264`.

```sh
python3 platform/pc/tools/hdpack/vh_vita_movies.py \
  '/path/to/your/Vandal Hearts (USA).bin' --out "$HOME/vandal-hearts-vita-movies"
```

Copy the sector-named MP4s to `ux0:data/vandalhearts/movies/`. The supported
input is video-only fast-start MP4 with H.264 Constrained Baseline, level 3.0,
limited-range `yuv420p` at the original 320×240 and 15 FPS. The game plays XA
audio from the disc. Set `VH_VITA_H264=0` in the Vita INI to use disc MDEC
playback. MDEC is also the fallback if replacement playback fails. Keep the
replacements local.
