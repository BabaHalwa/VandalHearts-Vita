# Vita development

This checkout contains the GXM Fast source kit. The full private history
contains the first Vita port, software renderer optimizations, experimental
GXM and vitaGL renderers, native FMV work, diagnostics, scheduling replays,
audio changes and a separate high-resolution experiment.

Keep native 320x240 as the baseline. Measure frame pacing on Vita at stock
clocks, including the opening transformation with audio enabled. Keep the
software replay and hardware mode comparisons separate. Preserve PS1 ordering
and exact reference comparisons when developing scheduling improvements.
