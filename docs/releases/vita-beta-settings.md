# Vita beta INI coverage

The menu reads and writes `ux0:data/vandalhearts/vandalhearts.ini`. Existing valid entries take precedence on boot. Reset writes the supported beta defaults together and preserves other keys. A star marks a saved change that needs restart. The Vita build writes a reference copy named `vandalhearts-beta-defaults.ini` beside the VPK.

| Menu | Keys and beta defaults |
| --- | --- |
| Graphics | `VH_ASPECT=16:9`, `VH_GXM_SCALE=2`, `VH_VITA_GPU=1`, `VH_WIDE_EFFECTS=1`, `VH_PANORAMA_FIX=1`, `VH_PORTRAIT_EXACT=1` |
| Performance | `VH_POWER_PROFILE=performance`, `VH_GXM_DENSE_EFFECT_PATCH=1`, `VH_THREADS=4`, `VH_SPU_REFILL=batch`, `VH_RENDER_WORKER=1`, `VH_GXM_HIRES_OPAQUE=1`, `VH_XA_PREFETCH=0` |
| Movies | `VH_VITA_H264=1` selects optional H.264 for the next movie. The status counts recognizable MP4 headers. The player verifies decoding and falls back to MDEC as needed. |
| Advanced | `VH_GXM_SCHEDULE=C`, `VH_ATLAS_ENTRY_LIMIT=1024`, `VH_WIDE_POLICY=auto`, `VH_WIDE_LAYOUT=packed`, `VH_WIDE_SCALE=2`, `VH_INTERNAL_SCALE=1` (fixed on Vita), `VH_VITA_GPU_BLEND=1`, `VH_GXM_EFFECT_PATCHES=1`, `VH_ACCURATE=1`, `VH_RCNT1_NORMALIZE=0`, `VH_HDPACK=0`, `VH_FAST_BOOT=1` |
| Diagnostics | `VH_FPS_DISPLAY=0`, `VH_WIDE_OSD=0`, `VH_MULTICORE_OSD=0`, `VH_PROFILE=0`, `VH_VERBOSE=0`, `VH_FPS_LOG=0`, `VH_AUDIO_BYPASS=0`, `VH_SEQ_MUTE=0` |
| Controls | `VH_CAM_INVERT_X=0`, `VH_CAM_INVERT_Y=1`, `VH_BUTTON_LABELS=0` |
| Game & Saves | The existing tactical-rules, available language/region/disc, and card selectors are retained. Their configuration keys are `VH_TACTICAL`, `VH_LANG`, `VH_REGION`, `VH_DISC_ID` and `VH_ACTIVE_CARD_NAME`. |

The menu applies power profiles, scheduling, camera inversion, button labels, diagnostic overlays, frame profiling, and verbosity immediately. Changes to GPU layouts, internal allocations, audio refills or worker scheduling take effect after restart. Set both GXM and widescreen resolution to native for 426×240 widescreen. HD wings require HD GXM. The fourth-core request falls back to standard multicore without CAPUnlocker.

Manual configuration remains available for user-supplied paths and data overrides. These include `VH_DEPLOY_DIR`, `VH_DISC_IMAGE`, `VH_LANGPACK`, `VH_HD_PACK`, `VH_MOVIE_SUBS` and `VH_GTE_EXACT`. Vita installation uses the documented data directories. `VH_SCALE`, `VH_FULLSCREEN`, `VH_RASTER_THREADS` and desktop HD video/WebP controls belong to desktop output or optional backends.

The developer-only overrides cover boot automation (`VH_SMOKE*`), per-subsystem traces (`VH_AI_LOG`, `VH_AUDIO_LOG`, `VH_CAM_LOG`, `VH_CAM_OSD`, `VH_CD_LOG`, `VH_GTE_LOG`, `VH_MTX_LOG`, `VH_RAND_LOG`, `VH_SEQ_LOG`, `VH_SFX_LOG`, `VH_UI_LOG`, `VH_XA_LOG`, `VH_XA_CSV` and primitive/terrain traces), SPU instrument probes and filter coefficients (`VH_SPU_*`), game/geometry comparisons (`VH_BALANCE_DUMP`, `VH_GTE_AB*`), capture and replay (`VH_GPU_RECORD*`, `VH_GPU_REPLAY*`, `VH_GPU_BENCH*`, `VH_VRAM_DUMP*`, `VH_WIDE_VALIDATE*` and HD trace/dump paths), and test flags for respective builds. Availability depends on the chosen backend and compile-time switches. Those tools can create separate capture and trace files. Normal beta log rotation applies to `VandalHearts-Beta.log`.

## Power profiles

| Menu value | INI value | CPU / GPU / BUS / XBAR (MHz) |
| --- | --- | --- |
| System-managed | `system` | Firmware or external profile controls all clocks |
| Battery Saver | `battery` | 333 / 111 / 222 / 111 |
| Performance (default) | `performance` | 444 / 222 / 222 / 166 |
| Maximum | `maximum` | 500 / 222 / 222 / 166, with a 444 CPU request if 500 cannot be confirmed |

The game requests clocks at startup and when the saved profile changes. Selecting System-managed makes zero setter calls. A previous frequency may persist until the firmware or external profile changes it. The Performance screen shows the ScePower readback when entered or after a change. A question mark means a getter did not return a usable value. A plugin can intercept setters and getters, so a number represents what the API reports. Maximum needs a compatible plugin for 500 MHz. If one masks 500 MHz, System-managed leaves the external profile in control. [VitaSDK ScePower](https://docs.vitasdk.org/group__ScePowerUser.html) · [PSVshell clock hooks](https://github.com/Electry/PSVshell/blob/master/src/main.c)
