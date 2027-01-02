"""Fails when game files, files made from the game, or private details are in the source or in a release.

python check.py                 this folder
python check.py <release.zip>   a release
"""
import fnmatch, re, sys, zipfile
from pathlib import Path

HERE = Path(__file__).resolve().parent
# Made from the game, or the game itself.
NAMES = """output_*.cpp main_output.cpp functions.h output_extra.cpp control-text.txt all-game-text.txt game-text-in-order.txt every.pkl
mktext2.py game-symbols.txt archive-file-names.txt sdk_symbols.csv totaldb.dsy game.ico game.exe built.txt settings.ini
*.nwa *.bik *.bf *.dol *.rel *.iso *.rvz *.wbfs *.gcz *.wad *.sav *.log *-log.txt *-log-*.txt *.o *.obj *.pdb fst.bin boot.bin bi2.bin apploader.img""".split()
FOLDERS = {"save-data", "friend-save", "shader-cache", "bink-audio", "data", "recompdata", "generated"}
# What a release may hold all the same: our own objects, without game code.
RELEASE = {"build-files/runtime/main.o", "build-files/runtime/program.o"}
COMPILER = "build-files/toolchain/"
# Each function the recompiler makes starts like this, and each instruction has such a line.
GAME_CODE = re.compile(rb"^// 0x8[0-9A-F]{7}: [0-9A-F]{8}\r?$|^ +// 0x8[0-9A-F]{7}: [0-9A-F]{8}\r?$", re.M)
MAGIC = {b"BIKi": "a movie", b"BIKh": "a movie", b"\x5d\x1c\x9e\xa3": "a Wii disc", b"RY2E": "a disc header"}
PRIVATE = re.compile(rb"[A-Za-z]:(?:\\\\?|/)Users(?:\\\\?|/)(?!<)\w|\b[\w.+-]+@(?:gmail|outlook|hotmail|yahoo|icloud)\.com", re.I)


def problems(name, data, release=False):
    path, last = name.split("/"), name.split("/")[-1]
    if release and name.startswith(COMPILER):
        return
    if name not in RELEASE or not release:
        for n in NAMES:
            if fnmatch.fnmatch(last.lower(), n.lower()):
                yield f"{name}: files named {n} don't belong here"
    for f in FOLDERS & set(path[:-1]):
        yield f"{name}: the folder {f} doesn't belong here"
    if data[:4] in MAGIC or data[0x18:0x1c] in MAGIC:
        yield f"{name}: looks like {MAGIC.get(data[:4]) or MAGIC.get(data[0x18:0x1c])}"
    if GAME_CODE.search(data):
        yield f"{name}: has recompiled game code in it"
    if last != "Licenses.txt" and PRIVATE.search(data):        # authors of libraries give their addresses there
        yield f"{name}: has a private detail in it: {PRIVATE.search(data)[0]!r}"


def folder(root):
    for f in sorted(root.rglob("*")):
        name = f.relative_to(root).as_posix()
        if f.is_file() and not name.startswith((".git/", "build/", "__pycache__/")):
            yield from problems(name, f.read_bytes())


def archive(path):
    with zipfile.ZipFile(path) as z:
        for name in z.namelist():
            yield from problems(name, z.read(name), True)


def stop_if(found):
    found = list(found)
    if found:
        sys.exit("\n".join(found))


if __name__ == "__main__":
    # The check has to notice what it is for.
    assert list(problems("a/output_3.cpp", b"")) and list(problems("x.txt", b"    // 0x80005FB4: 7C0802A6\n")) and list(problems("x", b"BIKi...."))
    assert list(problems("x", b"C:\\Users\\" + b"someone")) and not list(problems("src/main.cpp", b"int main() {}"))
    target = Path(sys.argv[1]) if len(sys.argv) > 1 else HERE
    stop_if(folder(target) if target.is_dir() else archive(target))
    print("nothing forbidden found in", target.name)
