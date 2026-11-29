# Publication review

The upstream GPL grant applies to original port work. It excludes the decompiled Konami implementation and original game data. The final loader reads the audited game data and Sony glyphs at runtime, while the executable still links decompiled code. Neither an archive listing nor the ELF audit establishes permission to redistribute the combined binary. [Pinned upstream NOTICE](https://github.com/HalmyLyseas/VandalHearts-PcPort/blob/14552fffa0e0b47e02b57592e274fc6e7a649923/NOTICE)

The staged source archive contains the reviewed port layer, packaging and build logic, and SHA-guarded port changes for a separately supplied local matching game-source checkout. It contains no game-source tree, disc, BIOS, generated retail payloads, movies, captures or private Git history. This archive documents the port's source and assists private reconstruction. It is not complete corresponding source for public distribution of the combined binary.

Redistribution review still needs to address rights to the decompiled code and residual content, the exact linked dependency revisions and licenses, and complete corresponding source for the combined build. GPLv2 section 3 covers corresponding source for object-code distribution, including relevant build and installation scripts. [GPL-2.0 section 3](https://opensource.org/license/gpl-2.0)

The separate converter bundles local FFmpeg and x264 tools with their exact source archives, reproduction script, configuration and notices. It ships no game footage and requires no access to the Vita executable. Treat any applicable H.264 patent and jurisdiction questions separately from open-source license compliance. [FFmpeg license terms](https://ffmpeg.org/legal.html) · [PyInstaller license](https://pyinstaller.org/en/stable/license.html)

## v0.1.0 Beta publication status

The [beta pre-release](https://github.com/BabaHalwa/VandalHearts-Vita/releases/tag/v0.1.0-beta) hosts the Vita VPK, the portable Windows converter, the port source kit and the checksum manifest. Availability does not establish redistribution permission. The converter source and recipes are in the port kit. The converter ZIP bundles the Microsoft VC runtime from CPython. Its additional Windows binary terms require downstream protections for Microsoft Distributable Code, and verification of those redistribution terms remains outstanding. [Python 3.13 license](https://docs.python.org/3.13/license.html) · [Microsoft Visual C++ redistribution](https://learn.microsoft.com/cpp/windows/redistributing-visual-cpp-files)

The customized LiveArea package was checked locally against the physically tested candidate. The SELF executable and SFO match, and the LiveArea assets are structurally valid. Redistribution rights for the customized imagery are unverified. The public port kit builds with generated placeholder artwork and contains none of those custom images.

The named-object audit identified and externalized 207 remaining retail objects (13,139 bytes), with the original pointer relocations and external BIOS font loading in place. The one retained named-object match was the 64-byte documented PS1 Studio Large reverb preset. This audit covers matched objects. The upstream exclusion of the linked decompiled Konami code still applies.

The source ZIP is the frozen source snapshot. See [the public README](https://github.com/BabaHalwa/VandalHearts-Vita/blob/main/README.md) for current download links and installation instructions.
