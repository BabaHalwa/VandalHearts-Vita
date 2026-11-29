# Vandal Hearts Vita v0.1.0 Beta

This first community beta pre-release publishes the reviewed Vita port source kit and the source for the optional Windows movie converter. The standalone Vita installer remains private while redistribution of the linked decompiled game code and customized LiveArea artwork is reviewed. The tested portable Windows converter binary is also held while its bundled Microsoft runtime terms are reviewed.

The physical Vita candidate runs the USA game natively and supports GXM hardware rendering, 640×480 4:3 and genuine 854×480 widescreen, corrected PS1 blending and portraits, faster dense effects, and multicore processing. It keeps original game timing and offers optional hardware H.264 playback with original MDEC fallback, persistent settings, and four clock profiles. At startup it reconstructs game data from the user's disc and loads a user-supplied BIOS font. File validation errors stay on screen with retry and exit controls.

Ordinary gameplay targets the original 30 FPS cadence. Heavy transformations can still slow it down. Some scenes retain 4:3, and hardware movie playback can fall back to MDEC. A compatible plugin is optional for maximum clocks or the fourth core. Campaign coverage is incomplete. The 60 FPS experiment is separate.

See the repository README for local build and Vita installation instructions, required USA BIN and BIOS or KROMDAT input, and optional movie conversion. The source kit excludes the matching game-source tree and requires a separate local checkout at the documented upstream revision.
