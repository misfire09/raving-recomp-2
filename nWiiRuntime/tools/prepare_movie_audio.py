"""Decode locally owned Bink movie audio for the runtime's host audio bridge."""
import argparse
import pathlib
import shutil
import struct
import subprocess
import tempfile


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--game", required=True, type=pathlib.Path, help="Extracted DATA directory")
    parser.add_argument("--ffmpeg", default="ffmpeg", help="FFmpeg executable")
    parser.add_argument("--output", type=pathlib.Path)
    parser.add_argument("--all", action="store_true", help="Prepare every movie with audio")
    args = parser.parse_args()
    videos = args.game / "files" / "videos"
    output = args.output or args.game.parent / "bink-audio"
    movies = sorted(videos.glob("*.bik") if args.all else videos.glob("INTRO*.bik"))
    if not movies:
        parser.error(f"No matching movies in {videos}")
    output.mkdir(parents=True, exist_ok=True)
    for movie in movies:
        target = output / (movie.name + ".nwa")
        if target.exists():
            with target.open("rb") as f:
                header = f.read(24)
            if len(header) == 24 and header[:4] == b"NWA1" and struct.unpack_from("<Q", header, 8)[0] == movie.stat().st_size:
                print(f"Already prepared {movie.name}", flush=True)
                continue
        with tempfile.TemporaryDirectory(dir=output) as temp:
            raw = pathlib.Path(temp) / "audio.pcm"
            result = subprocess.run(
                [args.ffmpeg, "-nostdin", "-hide_banner", "-loglevel", "error", "-i", str(movie),
                 "-map", "0:a:0", "-vn", "-ar", "32000", "-ac", "2", "-f", "s16le", str(raw)],
                capture_output=True, text=True)
            if result.returncode:
                if args.all and "matches no streams" in result.stderr:
                    print(f"No audio in {movie.name}", flush=True)
                    continue
                raise RuntimeError(f"{movie.name}: {result.stderr.strip()}")
            size = raw.stat().st_size
            if not size or size % 4:
                raise RuntimeError(f"Invalid stereo PCM from {movie.name}")
            staged = pathlib.Path(temp) / "movie.nwa"
            with staged.open("wb") as dest, raw.open("rb") as src:
                dest.write(struct.pack("<4sIQQ", b"NWA1", 32000, movie.stat().st_size, size // 4))
                shutil.copyfileobj(src, dest)
            staged.replace(target)
            print(f"Prepared {movie.name}: {size // 4 / 32000:.2f}s", flush=True)


if __name__ == "__main__":
    main()
