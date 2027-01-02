# Notices

**Raving Recomp is a changed version of [NWiiRecomp](https://github.com/BlackLineInteractive/NWiiRecomp) by Volodymyr Vovchok (BlackLine Interactive).** Copyright (c) 2026 Volodymyr Vovchok. The recompiler (`recompiler/`) and the base of the runtime (`nWiiRuntime/`) are their work, changed here for one game.

The whole project is under NWiiRecomp's license, unchanged, in [LICENSE](LICENSE). In short: **non-commercial only** (no selling, no paid subscriptions, no adverts), keep the notices, and no training of AI models with the code. The text in LICENSE is what counts. The source is public, but this is not "open source" in the sense of the Open Source Definition, which doesn't allow limits on commercial use.

## The game

Not made, approved or supported by Ubisoft or Nintendo. Rayman, Raving Rabbids and Wii belong to their owners. No part of the game is in this repository or in the releases. What you build from your own copy contains the game, so its copyright applies to that.

## Other people's work

| What | Used for | License |
|---|---|---|
| [SDL 2](https://github.com/libsdl-org/SDL) 2.28.5 | window, sound, controllers | zlib |
| [glad](https://github.com/Dav1dde/glad) 0.1.36 | OpenGL | MIT |
| [toml++](https://github.com/marzer/tomlplusplus) 3.4.0 | settings of the recompiler | MIT |
| minih264, h264bsd, Monocypher | online play, in `nWiiRuntime/third_party` with their licenses | see there |
| [DejaVu Sans](https://dejavu-fonts.github.io) | the letters in the menus (`ui_font.h`, `overlay_font.h`) | [licenses/DejaVu.txt](licenses/DejaVu.txt) |
| [LLVM-MinGW](https://github.com/mstorsjo/llvm-mingw) 20261215 | the compiler in the release | Apache 2.0 with LLVM exceptions; MinGW-w64's own |

All the texts are in `Licenses.txt` in each release.
