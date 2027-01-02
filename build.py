"""Builds the release zip. No part of the game is needed for it or ends up in it.

python build.py --toolchain <LLVM-MinGW folder> --deps <folder with SDL2, glad and toml++> [--out <folder>]

Needs Windows with the .NET Framework 4 (its csc.exe), Python 3, git, CMake and Ninja.
--deps holds sdl2-src, glad-src and tomlplusplus-src; README.md says which versions.
The versions matter: online play only works between programs that are identical.
"""
import argparse, hashlib, os, re, shutil, subprocess, sys, zipfile
from pathlib import Path

import check

HERE = Path(__file__).resolve().parent
VERSION = "0.38.0"          # the middle number is the game's version, the last one the release's

ask = argparse.ArgumentParser()
ask.add_argument("--toolchain", type=Path, required=True)
ask.add_argument("--deps", type=Path, required=True)
ask.add_argument("--out", type=Path, default=HERE / "build")
ask.add_argument("--cmake", default="cmake")
ask.add_argument("--ninja", default="ninja")
ask.add_argument("--jobs", type=int, default=max(1, os.cpu_count() // 2))
args = ask.parse_args()
TC, DEPS, OUT = args.toolchain.resolve(), args.deps.resolve(), args.out.resolve()
RT, OBJ, REL = HERE / "nWiiRuntime", OUT / "runtime", OUT / "release"
PARTS = REL / "build-files"
CSC = Path(os.environ["SystemRoot"], r"Microsoft.NET\Framework64\v4.0.30319\csc.exe")

RULES = "-fwrapv -fno-strict-aliasing -ffp-contract=off -fno-delete-null-pointer-checks -fno-strict-float-cast-overflow"
COMPILE = f"-std=gnu++20 -O1 {RULES} -DNDEBUG -w -include runtime/compat.h -Iruntime/include -Iruntime/src"
SYSTEM = "opengl32 ws2_32 bcrypt setupapi imm32 version winmm ole32 oleaut32 gdi32 user32 advapi32 shell32 xinput"
LINK = ("runtime/main.o runtime/program.o -static -s -Lruntime/lib -lnwiiruntime -lnwiionline3p -lglad -lSDL2 "
        + " ".join("-l" + n for n in SYSTEM.split())
        + " -Wl,--stack,16777216 -Wl,--no-insert-timestamp -o RavingRecomp.exe")


def run(*command, cwd=HERE):
    r = subprocess.run([str(c) for c in command], cwd=cwd, capture_output=True, text=True, errors="replace")
    if r.returncode:
        sys.exit(f"FAILED: {command[0]}\n{(r.stdout + r.stderr)[-3000:]}")


def copy(source, target):
    target.parent.mkdir(parents=True, exist_ok=True)
    shutil.copy2(source, target)


def runtime():
    p = lambda x: Path(x).as_posix()
    run(args.cmake, "-G", "Ninja", "-S", p(HERE / "runtime"), "-B", p(OBJ), f"-DCMAKE_MAKE_PROGRAM={shutil.which(args.ninja)}",
        f"-DTC={p(TC)}", f"-DCMAKE_TOOLCHAIN_FILE={p(HERE / 'runtime/toolchain.cmake')}", f"-DRUNTIME_SOURCE={p(RT)}",
        "-DCMAKE_BUILD_TYPE=Release", f"-DCMAKE_C_FLAGS={RULES}", f"-DCMAKE_CXX_FLAGS={RULES}",
        "-DCMAKE_C_FLAGS_RELEASE=-O2 -DNDEBUG", "-DCMAKE_CXX_FLAGS_RELEASE=-O2 -DNDEBUG",
        *[f"-DFETCHCONTENT_SOURCE_DIR_{n.upper()}={p(DEPS / (n + '-src'))}" for n in ("sdl2", "glad", "tomlplusplus")],
        # SDL would ask git, whose answer depends on how SDL was downloaded, and then the finished programs differ.
        "-DSDL_SOURCE_VERSION=release-2.28.5-0-g15ead9a40", f"-DPython_EXECUTABLE={p(sys.executable)}")
    run(args.ninja, "-C", OBJ, "-j", args.jobs, "nwiiruntime", "ravingmain")


def parts():
    """What the build on the player's PC needs."""
    inc = PARTS / "runtime"
    copy(HERE / "runtime/compat.h", inc / "compat.h")
    for part in ("include", "src"):
        for h in (RT / part).rglob("*"):
            if h.suffix in (".h", ".inc", ".hpp"):
                copy(h, inc / part / h.relative_to(RT / part))
    for lib in ("nWiiRuntime/libnwiiruntime.a", "nWiiRuntime/libnwiionline3p.a", "_deps/glad-build/libglad.a", "_deps/sdl2-build/libSDL2.a"):
        copy(OBJ / lib, inc / "lib" / Path(lib).name)
    copy(next((OBJ / "CMakeFiles/ravingmain.dir").rglob("main.cpp.obj")), inc / "main.o")
    res = OUT / "res"
    copy(HERE / "icon/setup.ico", res / "game.ico")
    number = VERSION.split(".")[1]
    rc = (HERE / "runtime/game.rc").read_text()
    (res / "game.rc").write_text(re.sub(r'"v\d+"', f'"v{number}"', re.sub(r"0,\d+,0,0", f"0,{number},0,0", rc)))
    run(TC / "bin/x86_64-w64-mingw32-windres.exe", "-DHAVE_GAME_ICON", "-I", res, res / "game.rc", inc / "program.o")

    (PARTS / "tools").mkdir(parents=True)
    rec = HERE / "recompiler"
    run(TC / "bin/clang++.exe", "-std=c++20", "-O2", "-static", "-s", "-w", "-DNOMINMAX",
        *["-I" + str(i) for i in (rec / "nWiiRecomp/include", rec / "nWiiAnalyzer/include", RT / "include", DEPS / "tomlplusplus-src/include")],
        *(rec / "nWiiRecomp/src").glob("*.cpp"), *(rec / "nWiiAnalyzer/src").glob("*.cpp"), RT / "src/core/loader.cpp",
        "-Wl,--no-insert-timestamp", "-o", PARTS / "tools/nwiirecomp.exe")
    for f in ("recompile.toml", "symbols.csv", "control-text.recipe"):
        copy(HERE / f, PARTS / f)
    shutil.copytree(HERE / "edits", PARTS / "edits")
    (PARTS / "compile.txt").write_text(COMPILE)
    (PARTS / "link.txt").write_text(LINK)
    # Only the parts of the compiler that the game needs. The list was made with the game's code at hand.
    for f in (HERE / "toolchain-files.txt").read_text().split("\n"):
        if f:
            copy(TC / f, PARTS / "toolchain" / f)
    files = sorted(f.relative_to(PARTS).as_posix() for f in PARTS.rglob("*") if f.is_file())
    sha = hashlib.sha256()
    for f in files:
        sha.update(f.encode() + b"\0" + hashlib.sha256((PARTS / f).read_bytes()).digest())
    (PARTS / "build-files.txt").write_text("\n".join(files), newline="\n")
    (PARTS / "build-id.txt").write_text(sha.hexdigest()[:16])


def licences():
    mingw = TC / "x86_64-w64-mingw32/share/mingw32"
    texts = [("NWiiRecomp by Volodymyr Vovchok (BlackLine Interactive)\nThe recompiler and the base of the runtime. Changed for this game. Not for commercial use.", HERE / "LICENSE"),
             ("SDL 2", DEPS / "sdl2-src/LICENSE.txt"), ("glad", DEPS / "glad-src/LICENSE"), ("toml++", DEPS / "tomlplusplus-src/LICENSE"),
             ("minih264", RT / "third_party/minih264/LICENSE"), ("h264bsd", RT / "third_party/h264bsd/LICENSE.md"),
             ("Monocypher", RT / "third_party/monocypher/LICENCE.md"),
             ("DejaVu Sans (the letters in the menus)", HERE / "licenses/DejaVu.txt"),
             ("LLVM, clang, lld, libc++, libunwind and compiler-rt (LLVM-MinGW 20261215)", TC / "LICENSE.TXT"),
             ("MinGW-w64", mingw / "COPYING.MinGW-w64.txt"), ("MinGW-w64 runtime", mingw / "COPYING.MinGW-w64-runtime.txt"),
             ("winpthreads", mingw / "COPYING.winpthreads.txt")]
    text = "Raving Recomp is a free fan project. It is not made or approved by Ubisoft or Nintendo.\nIt is built on the work of these people:\n"
    for name, f in texts:
        text += "\n" + "=" * 78 + "\n" + name + "\n" + "=" * 78 + "\n\n" + f.read_text(encoding="utf-8", errors="replace").strip() + "\n"
    (REL / "Licenses.txt").write_text(text, encoding="utf-8", newline="\r\n")


def program():
    version, terms = OUT / "Version.cs", OUT / "licence.txt"
    version.write_text(f'[assembly: System.Reflection.AssemblyVersion("{VERSION}.0")]')
    terms.write_text((HERE / "program/notice.txt").read_text() + (HERE / "LICENSE").read_text())
    run(CSC, "-nologo", "-target:winexe", "-platform:x64", "-optimize+", "-main:Start", r"-win32icon:icon\setup.ico", f"-out:{REL / 'RavingRecomp.exe'}",
        "-r:System.Windows.Forms.dll", "-r:System.Drawing.dll", r"program\*.cs", version, "-res:game-files.txt,game-files.txt", f"-res:{terms},licence.txt")


def pack():
    for f in ("recomplauncher.json", "README.md", "NOTICE.md"):
        copy(HERE / f, REL / f)
    target = OUT / f"RavingRecomp-v{VERSION}-Windows-x64.zip"
    with zipfile.ZipFile(target, "w", zipfile.ZIP_DEFLATED, compresslevel=9) as z:
        for f in sorted(x for x in REL.rglob("*") if x.is_file()):
            z.write(f, f.relative_to(REL).as_posix())
    check.stop_if(check.archive(target))
    print(target, f"{target.stat().st_size / 1048576:.0f} MB, sha256", hashlib.sha256(target.read_bytes()).hexdigest())


if __name__ == "__main__":
    check.stop_if(check.folder(HERE))
    shutil.rmtree(REL, ignore_errors=True)
    for step in (runtime, parts, licences, program, pack):
        step()
