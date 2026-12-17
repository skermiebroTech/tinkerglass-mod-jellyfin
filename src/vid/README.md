# src/vid

`hwdec.c` and `dispout.c` are unchanged copies from PC Display
(https://github.com/tinkerglass-org/tinkerglass-mod-pcdisplay, `bridge/`, commit
`45ab8da22f465234fcb79af62d4e3f007b49fbf8`, AGPL-3.0-or-later). Do not edit them here: change
them there and copy them again.

`bridge.h` is this mod's replacement for PC Display's header of that name. It declares only what
the two files need. `vout_hw.c` gives them their helpers and puts them behind `../vout.h`.
