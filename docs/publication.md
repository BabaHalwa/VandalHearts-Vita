# Publication scope

This source kit is a new history derived from the working tree of Vita milestone
`18be72f3661b91884061ed120c797f1ab972f0ad`. The original development history
was archived privately. A separate GitHub repository is needed to publish this
history without putting it in the existing upstream fork network.

| Material | Treatment |
| --- | --- |
| Native port, clean-room interface headers, tools and documentation from HalmyLyseas, and Vita contributions by Muhammad Abdullah | Relevant source retained, with upstream attribution and GPL-2.0 terms for the original implementation |
| Matching game code, headers, assembler includes and symbol map | The upstream notice excludes the shao113 decompilation and matching configuration from its GPL grant. The local build uses these files from the separately supplied pinned PC-port source tree and applies Vita-authored edits |
| `pc_battle_data.c`, `pc_unit_anim_data.c`, `pc_sprite_box_quads.c`, `pc_event_anim_data.c` | Generated only in the private build from the verified USA executable and local symbol map |
| BIOS font, string table, spell and item descriptions, event entities, relocated static data and extracted include payloads | Generated only in the private build from user inputs |
| Movie narration transcriptions, screenshots, retail graphics, original discs, BIOS, converted movies, traces, VRAM dumps and older VPKs | Omitted from the publication history |
| `pc_raster.c`, `libcd.c` | The source reports a DuckStation/Mednafen-derived rasterizer and an Octoshock seek model. The exact donor revisions and applicable terms have not been established for redistributing these mixed files. The local build applies Vita-authored edits to the pinned, locally supplied copies |
| `pc_lang_font.c`, `pc_balance.c` | The font code identifies a routine derived verbatim from the game renderer. The balance source includes tables based on retail battle values and references to retail strings. Both stay in the separately supplied source, with the Vita compatibility edit applied locally |
| VitaSDK, SDL2, OpenAL, optional FFmpeg | External dependencies, with their own notices and terms. No dependency binaries are shipped |

`tools/vita_source_changes.json` records the Vita-authored changes to six
separately supplied files. It carries insertion and replacement text, line
ranges and SHA-256 checks. The upstream context and removed text stay with
the user-supplied source. The result is checked byte-for-byte against the
milestone hashes before compilation.

The included `NOTICE`, `CREDITS`, and `DISCLAIMER` are retained from upstream.
The upstream notice describes the scope of its broader PC repository. The
table above describes this checkout. Vandal Hearts is Konami's work. Sony's
BIOS and PsyQ material remain subject to their own rights.

## v0.1.0-vita-alpha source release

The GXM Fast source kit preserves native 320×240 rendering, Mode C scheduling,
SPU optimizations, asynchronous diagnostics and optional Vita H.264 playback.
Mode A remains available for comparison. See the README for the measured
hardware replay results and the local build steps. See the
[release notes](releases/v0.1.0-vita-alpha.md) for validation status.

The VPK currently links generated static data and glyphs into its executable.
Moving those assets to runtime files would require replacing relocations and
initializers for native pointers and mutable globals, and testing loader order
on hardware. It would still leave the separately licensed game source and
mixed backend components in the executable. This release therefore uses a
user-side build and installation process. There is no binary attachment or
download of the separately supplied game source.
