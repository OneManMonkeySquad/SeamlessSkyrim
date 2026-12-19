"""A recording (bridge `record`, a route's {"record": seconds} step) as a GIF and an MP4.

usage: python make_gif.py <recording folder> <output without extension>
           [--from ms] [--to ms] [--crop left,top,width,height] [--max-mb 7.9] [--no-mp4]

--from/--to cut by the ms in the frames' names; --crop is in fractions of the frame (a doorway
seen from afar is a few percent of it). The GIF is made smaller step by step until it fits
--max-mb: a moving camera changes every pixel of every frame, so a GIF of a walk costs ~1 MB a
second at 640 wide. The MP4 keeps the recording's size.
"""

import argparse
import os
import pathlib
import subprocess
import tempfile

# Width and frames a second, tried in turn until the GIF fits.
STEPS = [(720, 15), (640, 15), (640, 12), (560, 12), (480, 12)]


def concat_list(frames: list[tuple[float, pathlib.Path]]) -> pathlib.Path:
    # Each frame shown for as long as it was on screen: the game's frames aren't evenly spaced
    # (a hitch at a crossing), and a fixed rate would speed the walk up after one.
    path = pathlib.Path(tempfile.gettempdir()) / f"make_gif_{os.getpid()}.txt"
    with open(path, "w") as out:
        for (ms, frame), following in zip(frames, frames[1:] + [None]):
            seconds = ((following[0] - ms) if following else 33.3) / 1000
            out.write(f"file '{frame.as_posix()}'\nduration {seconds:.4f}\n")
        out.write(f"file '{frames[-1][1].as_posix()}'\n")  # the concat demuxer drops the last duration otherwise
    return path


def main() -> None:
    parser = argparse.ArgumentParser()
    parser.add_argument("recording")
    parser.add_argument("out")
    parser.add_argument("--from", dest="start", type=float, default=0)
    parser.add_argument("--to", dest="end", type=float, default=1e12)
    parser.add_argument("--crop", default="")
    # The mod page takes GIFs under 8 MB.
    parser.add_argument("--max-mb", type=float, default=7.9)
    parser.add_argument("--no-mp4", action="store_true")
    args = parser.parse_args()

    frames = []
    for frame in sorted(pathlib.Path(args.recording).resolve().glob("frame_*.jpg")):
        ms = float(frame.stem.split("_")[2])
        if args.start <= ms <= args.end:
            frames.append((ms, frame))
    assert frames, "no frames in that folder and time"
    listing = concat_list(frames)
    crop = ""
    if args.crop:
        left, top, width, height = (float(v) for v in args.crop.split(","))
        crop = f"crop=iw*{width}:ih*{height}:iw*{left}:ih*{top},"
    out = pathlib.Path(args.out)
    out.parent.mkdir(parents=True, exist_ok=True)
    source = ["ffmpeg", "-y", "-loglevel", "error", "-f", "concat", "-safe", "0", "-i", str(listing)]

    gif = out.with_suffix(".gif")
    for width, fps in STEPS:
        # One palette for the whole clip (a palette per frame flickers); 128 colours and an ordered
        # dither cost less than the full 256 and error diffusion, for little difference at this size.
        graph = (f"{crop}fps={fps},scale={width}:-2:flags=lanczos,split[a][b];"
                 "[a]palettegen=max_colors=128:stats_mode=diff[p];[b][p]paletteuse=dither=bayer:bayer_scale=3:diff_mode=rectangle")
        subprocess.run(source + ["-vf", graph, "-loop", "0", str(gif)], check=True)
        if gif.stat().st_size <= args.max_mb * 1e6:
            break
    print(f"{gif}: {width} wide, {fps} fps, {gif.stat().st_size / 1e6:.1f} MB")
    if not args.no_mp4:
        mp4 = out.with_suffix(".mp4")
        subprocess.run(source + ["-vf", f"{crop}fps=30,scale=trunc(iw/2)*2:trunc(ih/2)*2", "-c:v", "libx264", "-crf", "21",
                                 "-preset", "slow", "-pix_fmt", "yuv420p", "-movflags", "+faststart", str(mp4)], check=True)
        print(f"{mp4}: {mp4.stat().st_size / 1e6:.1f} MB")
    print(f"{len(frames)} frames, {(frames[-1][0] - frames[0][0]) / 1000:.1f} s")
    listing.unlink()


if __name__ == "__main__":
    main()
