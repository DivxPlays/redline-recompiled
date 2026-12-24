# Redline Recompiled: its look

Recorded on 2026-11-10 by the starter kit, so new projects' looks don't repeat it.

- **Launcher direction:** *Classic* (taken; see the kit's `design/launchers.md`). Dark red and black, the headline
  ("Ready to race") with a red Play and Settings on the left, a large speedometer "R" emblem on the right, and a
  footer of links with the name and version.
- **Palette:** background `#1A0B0D` to `#060506`, accent red `#E3262E`, text `#F3EEEE` (Repo Trailers' `look`).
- **Trailer:** Repo Trailers style **2 Hype / fast cuts** (`hype-cuts`), chosen by the owner on 2026-11-12 for
  0.3.0: cuts on every beat, speed ramps, impact flashes and short punchy captions over a driving track. (0.1-0.2 used
  the starter default: text cards and captioned race clips.)

## README

Chosen by the owner on 2026-11-12 with `/kit:readme`, for 0.3.0, from 8 designs and 7 contents styles rendered by
GitHub (the choice page: https://claude.ai/artifact/AdG2EHGvdTWaJZR14Ty1fJ):

- **Design:** 14 Big Numbers: the emblem and title, then six figures as tiles (144 frames a second, 4x textures,
  32:9 ultrawide, 32 achievements, 8 languages, 0 files of the game), the alpha and AI notes, the contents, the
  trailer and the sections.
- **Contents style:** 16 Image Buttons: a centred row of outlined buttons, one per section
  (`docs/images/look-nav-<section>.svg`; 13 pixels a letter and 42 more wide, 40 high). 0.4.0 added Photo Mode, Your
  music, Steering wheels and HDR in the same style.
- **FAQ:** yes, as folded questions after the 4x textures section.
- Images: `docs/images/look-stat-0..5.svg` (400x200 tiles: `#1A0B0D` to `#060506`, a red `#E3262E` top edge, the
  figure in `#F3EEEE`, its label in red, a line in `#AE9FA1`) and `look-nav-*.svg` (`#1A0B0D` with a red outline),
  in system sans-serif type.
- **Game:** `Redline Recompiled v<version>` in the bottom-right corner and the window title.
