"""Check the upscaling methods Anime4K A, B and C in the renderer itself.

python playbackcheck.py playback.exe renderer.ax LAV-x64-folder component.exe

playback.exe is the one of D3D11FrameInterpolation. The picture that the renderer shows in the original size goes
through component.exe, and the result has to be the picture that the renderer shows larger.
Run it in a scratch directory. Needs a display of 3840x2160 and about 60 Hz.
"""
from fractions import Fraction
from pathlib import Path
import re
import subprocess
import sys

import av
import numpy as np


MODES = {9: ("Anime4K A", "0"), 10: ("Anime4K B", "1"), 11: ("Anime4K C", "")}


def capture(name):
    with open(name, "rb") as f:
        head = np.fromfile(f, np.int32, 10)
        image = np.fromfile(f, np.uint8).reshape(abs(head[2]), head[1], 4)[..., :3]
    return (image[::-1] if head[2] > 0 else image).astype(int)


def clip(name, w, h, rate, codec="libx264", pix="yuv420p", seconds=8, contrast=1, **options):
    path = Path(name)
    if path.exists():
        return
    rng = np.random.default_rng(3)
    y, x = np.mgrid[0:h, 0:2 * w].astype(np.float32)
    wide = np.full((h, 2 * w, 3), 200, np.float32)
    for _ in range(60):
        cx, cy, rx, ry = rng.uniform(0, 2 * w), rng.uniform(0, h), rng.uniform(h / 40, h / 4), rng.uniform(h / 40, h / 4)
        distance = (np.hypot((x - cx) / rx, (y - cy) / ry) - 1) * min(rx, ry)
        for color, cover in ((rng.uniform(20, 240, 3), .5 - distance), (rng.uniform(0, 50, 3), rng.uniform(1, 2) - abs(distance))):
            wide += (color - wide) * cover.clip(0, 1)[..., None]
    wide = np.rint(128 + (wide - 128) * contrast).astype(np.uint8)
    with av.open(str(path.with_suffix(".tmp")), "w", format="mpegts") as out:
        stream = out.add_stream(codec, rate=rate)
        ctx = stream.codec_context
        ctx.width, ctx.height, ctx.pix_fmt, ctx.gop_size = w, h, pix, 12
        ctx.options = {k.replace("_", "-"): v for k, v in options.items()}
        for i in range(int(seconds * rate)):
            left = 4 * i % w
            frame = av.VideoFrame.from_ndarray(wide[:, left:left + w], format="rgb24").reformat(format=pix)
            frame.pts, frame.time_base = i, 1 / rate
            out.mux(stream.encode(frame))
        out.mux(stream.encode(None))
    path.with_suffix(".tmp").replace(path)


def play(source, size, *commands):
    done = subprocess.run([PLAYBACK, RENDERER, LAV, str(Path(source).resolve()), *map(str, size), *commands],
                          stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=60)
    text = done.stdout.decode("mbcs", "replace")
    assert done.returncode == 0, text
    return text


def passes(text):
    count, name = re.findall(r"CNN passes: (\d+) \((.*?)\)", text)[-1]
    return int(count), name


def still(source, size, mode, *commands):
    text = play(source, size, "vp=0", f"upscaling={mode}", *commands, "pause", "seek=50", "dib=still.dib", "info")
    return capture("still.dib"), passes(text)[1]


def component(image, networks):
    h, w = image.shape[:2]
    np.dstack((image, np.full((h, w), 255))).astype(np.uint8).tofile("in.bgra")
    subprocess.run([COMPONENT, networks, str(w), str(h), "in.bgra", "out.rgba16f"], check=True)
    scale = 2 ** sum(network in "23" for network in networks)
    rgb = np.fromfile("out.rgba16f", np.float16).reshape(h * scale, w * scale, 4)[..., 2::-1].astype(np.float32)
    return rgb.clip(0, 1) * 255


def check(title, image, expected, limit=1):
    difference = abs(image - expected)
    print(f"{title:44} mean {difference.mean():.3f} max {difference.max():.2f}", flush=True)
    assert image.std() > 10 and difference.max() <= limit


def pictures():
    for source, w, h, scale in (("720p.ts", 1280, 720, 2), ("360p.ts", 640, 360, 4)):
        original, _ = still(source, (w, h), 2)
        for mode, (name, restore) in MODES.items():
            networks = (restore or "3") + "2" * (scale // 2 - (not restore))
            expected = component(original, networks)
            for option in ((), ("on",)):
                image, active = still(source, (w * scale, h * scale), mode, *option)
                assert active == name
                check(f"{source} x{scale} {name} {'interpolation on' if option else ''}", image, expected)


def rotated():
    # The video processor rotates before the networks, and its result is not exactly the rotated original. The shaders rotate afterwards.
    for hardware in (1, 0):
        original, _ = still("360p.ts", (640, 360), 2, f"hardware={hardware}")
        for angle, size in ((90, (720, 1280)), (180, (1280, 720)), (270, (720, 1280))):
            image, active = still("360p.ts", size, 9, f"hardware={hardware}", f"rotate={angle}")
            assert active == "Anime4K A"
            if hardware:
                expected = component(still("360p.ts", (size[0] // 2, size[1] // 2), 2, f"rotate={angle}")[0], "02")
            else:
                expected = np.rot90(component(original, "02"), -angle // 90)
            check(f"rotated by {angle}, {'video processor' if hardware else 'shaders'}", image, expected)


def formats():
    # These add dithering after the scaling. Without colors outside of RGB the picture has to be the same as with 8 bits.
    # With 16 bits such colors are not clipped before the networks, so the first clip would differ.
    eight, _ = still("pale.ts", (2560, 1440), 9, "format=8", "hardware=0")
    for bits in (10, 16):
        image, active = still("pale.ts", (2560, 1440), 9, f"format={bits}", "hardware=0")
        assert active == "Anime4K A"
        check(f"internal format of {bits} bits", image, eight, 3)


def sizes():
    for size in ((1920, 1080), (3200, 1800), (2560, 720), (1472, 828), (1280, 720), (960, 540)):
        plain, _ = still("720p.ts", size, 2)
        for mode, (name, _) in MODES.items():
            image, active = still("720p.ts", size, mode)
            difference = abs(image - plain)
            print(f"1280x720 to {size[0]}x{size[1]} {name}: {active}, difference to Catmull-Rom mean {difference.mean():.2f} max {difference.max()}", flush=True)
            if min(size[0] / 1280, size[1] / 720) > 1.2:
                assert active == name and .1 < difference.mean() < 5
            else:
                assert active == "inactive" and difference.max() == 0
    plain, _ = still("sdr10.ts", (2560, 1440), 2)
    image, active = still("sdr10.ts", (2560, 1440), 9)
    assert active == "inactive" and (image == plain).all()
    print("10 bit: inactive")


def running():
    for source, size in (("720p.ts", (2560, 1440)), ("1080p.ts", (3840, 2160))):
        for mode in (2, *MODES):
            text = play(source, size, "vp=0", f"upscaling={mode}", "on", "run", "wait=1500", "info", "wait=4000", "info")
            counts, name = [int(n) for n in re.findall(r"CNN passes: (\d+)", text)], passes(text)[1]
            drawn = [int(n) for n in re.findall(r"^drawn (\d+)", text, re.M)]
            dropped = [int(n) for n in re.findall(r"dropped (\d+)", text)]
            interpolation, = set(re.findall(r"Frame interpolation: (.*?), frames", text))
            frames = [int(n) for n in re.findall(r"frames: (\d+)", text)]
            skipped = [int(n) for n in re.findall(r"skipped: (\d+)", text)]
            print(f"{source} to {size[0]}x{size[1]} mode {mode} {name}: interpolation {interpolation}, in 4 s: {drawn[1] - drawn[0]} pictures drawn, "
                  f"{frames[1] - frames[0]} generated, {skipped[1] - skipped[0]} skipped, {dropped[1] - dropped[0]} dropped, "
                  f"{counts[1] - counts[0]} passes", flush=True)
            assert interpolation.startswith("on") and skipped[1] - skipped[0] <= 3 and dropped[1] == dropped[0]
            if mode in MODES:
                assert name == MODES[mode][0] and counts[1] - counts[0] >= 230


PLAYBACK, RENDERER, LAV, COMPONENT = (str(Path(p).resolve()) for p in sys.argv[1:5])
x264 = dict(preset="ultrafast", crf="8")
clip("720p.ts", 1280, 720, Fraction(24000, 1001), **x264)
clip("pale.ts", 1280, 720, Fraction(24000, 1001), contrast=.4, **x264)
clip("360p.ts", 640, 360, Fraction(24000, 1001), **x264)
clip("1080p.ts", 1920, 1080, Fraction(24000, 1001), **x264)
clip("sdr10.ts", 1280, 720, Fraction(24000, 1001), "libx265", "yuv420p10le", 4, preset="ultrafast", x265_params="log-level=error")
for part in sys.argv[5:] or ("pictures", "rotated", "formats", "sizes", "running"):
    print("==", part, flush=True)
    globals()[part]()
print("PASS")
