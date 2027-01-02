# Raving Recomp 2

Rayman Raving Rabbids 2 Recompiled to run natively on Windows.
Featuring native controller support, glyphs according to whatever controller you are using, native widescreen, and HIGHLY EXPERIMENTAL online play with up to 3 friends.

YOU WILL NEED EXTRACTED GAME FILES TO RECOMPILE THIS GAME, FROM YOUR OWN COPY.

THIS IS A VERY EARLY ACCESS RELEASE SO THE GAME MAY NOT RUN PERFECTLY YET.

<img width="569" height="800" alt="4807204-rayman-raving-rabbids-2-wii-front-cover" src="https://github.com/user-attachments/assets/92dec2b2-ab85-454c-83d9-9afb0883dc0a" />

No game files are in this repository or in the releases. This is a free fan project, not made or approved by Ubisoft or Nintendo. It is based on [NWiiRecomp](https://github.com/BlackLineInteractive/NWiiRecomp) by Volodymyr Vovchok (BlackLine Interactive) and is for non-commercial use only.

<img width="1918" height="1080" alt="image" src="https://github.com/user-attachments/assets/2b68c791-5e93-4b39-a8bd-10c03cba8b4e" />


## How to install

You need 64-bit Windows, about 2.5 GB of free space while the game is built, and your own copy of the Wii game, North American version (RY2E41), as a folder with `sys` and `files` in it. To get that folder from a disc image, right-click the game in Dolphin and choose Properties, Filesystem, then right-click the disc and choose Extract Entire Disc.

**Setup.** Simply download the setup.exe file, guide it to your game files and the game will instantly start compiling ( ~ 10 - 20 mins, one time).

**Portable zip**, in releases that have a file named `RavingRecomp-v...-Windows-x64.zip`. It installs nothing and is also the file for launchers.

- **With a launcher** (RecompLauncher or Quiver): choose your game folder when it asks for your copy.
- **Without one:** extract the whole zip to a folder with a short, plain English name and start `RavingRecomp.exe`. It shows a window that builds the game. After that, the same program starts the game.

## How to update

**Setup.** Download the newest launcher, and it will automatically detect your game, update and recompile it.

**Portable zip.** A launcher does it for you. Without one, extract the new zip over the old folder and start `RavingRecomp.exe`. It builds the game again and leaves saves and settings alone.

## The portable version's files

Everything that is made goes to one folder: the one the launcher gives, or `data` beside the program. Saves are in `save-data`, settings in `settings.ini`, logs in `logs`. On the same drive your game files are linked instead of copied, so they take no more space. To build the game again by hand, delete `built.txt`.

Coming from the older Setup? This version keeps its own data and doesn't touch the installed one. To take your progress along, copy the folder `save-data` from the installed game into the new data folder.

Online play needs the same release on every PC. Linux and the Steam Deck (through Proton) are untested.

## AI disclosure

THIS PROJECT WAS CREATED USING CLAUDE OPUS 5.5 AND CODEX RUNNING 6.2 SOL

The code is mostly AI-generated.

## Options

| | |
|---|---|
| `--prepare --game=<folder> --data <folder>` | builds the game without a window. Prints `progress 0.40 Text` lines, or `wrong-input game <reason>`. Without `--game` it uses the files the last build kept |
| `--play --data <folder>` | starts the game and waits for it |

Exit codes: 0 done, 1 could not be done, 2 unknown option, 20 not built yet.

## How it works

1. `recompiler/` turns the game's PowerPC program into C++. `symbols.csv` names the few functions that our code calls.
2. `program/Generated.cs` applies `edits/`, which hold only lines we added, by line number, and makes the code faster.
3. `program/GameText.cs` and `MovieSound.cs` make the texts and the movies' sound from the player's files. `control-text.recipe` holds our words and the places of the rest.
4. The result is compiled and linked with `nWiiRuntime/`, which stands in for the console and is built beforehand.

## Building a release

Needs Windows, Python 3, git, CMake, Ninja, [LLVM-MinGW](https://github.com/mstorsjo/llvm-mingw/releases) 20261215 (ucrt, x86_64), and a folder with SDL2 `release-2.28.5`, glad `v0.1.36` and toml++ `v3.4.0` checked out as `sdl2-src`, `glad-src` and `tomlplusplus-src`.

    python build.py --toolchain <LLVM-MinGW> --deps <folder>

The zip lands in `build/`. No game files are needed. Use exactly these versions: online play compares the finished programs. `.github/workflows/build.yml` does the same on GitHub for every push. `python check.py` fails when a file of the game gets into the source.

## License

NWiiRecomp's license, unchanged: [LICENSE](LICENSE). Non-commercial only. Credits and other licenses: [NOTICE.md](NOTICE.md).
