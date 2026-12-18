"""Check the displayed picture order, timing and exceptions of the renderer's frame interpolation.

python playbackcheck.py playback.exe renderer.ax LAV-x64-folder

A bright bar moves 8 of 1280 pixels per source frame, so its position in a back buffer tells which
point in time the picture shows: whole numbers are source frames, halves are generated midpoints.
Needs a display of about 60 Hz that is switched on. Do not use the computer during the timing tests.
"""
from fractions import Fraction
from pathlib import Path
import subprocess
import sys

import av
import numpy as np

W, H, STEP, BAR, FIRST, PERIOD = 1280, 720, 8, 48, 100, 130
FILM, TV, FAST = Fraction(24000, 1001), Fraction(30000, 1001), Fraction(60000, 1001)


def picture(n, fields=False):
    y = np.tile(np.linspace(30, 60, H, dtype="f")[:, None], (1, W))

    def bar(rows, pos):
        left = FIRST + STEP * (pos % PERIOD)
        x = np.arange(W) + .5
        edge = np.clip(x - left + .5, 0, 1) * np.clip(left + BAR - x + .5, 0, 1)
        rows += (225 - rows) * edge

    if fields:
        bar(y[::2], n)
        bar(y[1::2], n + .5)
    else:
        bar(y, n)
    yuv = np.full((H * 3 // 2, W), 128, "u1")
    yuv[:H] = np.rint(y)
    return yuv


def clip(name, rate, codec="libx264", pix="yuv420p", seconds=24, fields=False, **options):
    path = Path(name)
    if path.exists():
        return
    with av.open(str(path.with_suffix(".tmp")), "w", format="mpegts") as out:
        stream = out.add_stream(codec, rate=rate)
        ctx = stream.codec_context
        ctx.width, ctx.height, ctx.pix_fmt, ctx.gop_size = W, H, pix, 15
        ctx.options = {k.replace("_", "-"): v for k, v in options.items()}
        for i in range(int(seconds * rate)):
            frame = av.VideoFrame.from_ndarray(picture(i, fields), format="yuv420p").reformat(format=pix)
            frame.pts, frame.time_base = i, 1 / rate
            out.mux(stream.encode(frame))
        out.mux(stream.encode(None))
    path.with_suffix(".tmp").replace(path)


def make_clips():
    x264 = dict(preset="ultrafast", crf="10")
    clip("p30.ts", TV, **x264)
    clip("p24.ts", FILM, **x264)
    clip("p60.ts", FAST, **x264)
    clip("i30.ts", TV, fields=True, x264_params="tff=1", **x264)
    clip("hdr.ts", TV, "libx265", "yuv420p10le", 8, preset="ultrafast",
         x265_params="log-level=error:repeat-headers=1:hdr10=1:colorprim=bt2020:transfer=smpte2084:colormatrix=bt2020nc")
    clip("sdr10.ts", TV, "libx265", "yuv420p10le", 8, preset="ultrafast",
         x265_params="log-level=error:repeat-headers=1:colorprim=bt709:transfer=bt709:colormatrix=bt709")


def play(source, *commands, size=(960, 540)):
    args = [PLAYBACK, RENDERER, LAV, str(Path(source).resolve()), *map(str, size), *commands]
    done = subprocess.run(args, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=120)
    text = done.stdout.decode("mbcs", "replace")
    if done.returncode:
        raise AssertionError(text)
    return text


def trace(name):
    data = np.genfromtxt(name, delimiter=",", names=True)
    return data[data["center"] >= 0]


def position(data):
    """Source frame number, modulo the period."""
    return (data["center"] * W - FIRST - BAR / 2) / STEP


def steps(data):
    """Advance between consecutive pictures in source frames, without the jump back of the bar."""
    p = position(data)
    d = (np.diff(p) + PERIOD / 2) % PERIOD - PERIOD / 2
    ok = (np.abs(p[1:] - PERIOD / 2) < PERIOD / 2 - 3) & (np.abs(p[:-1] - PERIOD / 2) < PERIOD / 2 - 3)
    return d[ok]


def rate(data):
    return (len(data) - 1) * 1000 / (data["ms"][-1] - data["ms"][0])


def lag(data, fps):
    """Clock time minus content time of the source pictures in ms, up to a constant."""
    p = position(data)
    whole = (np.abs(p - np.rint(p)) < .1) & (p > 3) & (p < PERIOD - 3)
    period = PERIOD / fps * 1000
    t = data["clock"][whole] - p[whole] / fps * 1000
    angle = np.exp(2j * np.pi * t / period)
    return np.angle(angle.mean()) / 2 / np.pi * period, period


def intervals(data):
    """Display refreshes between consecutive presents, from DXGI."""
    known = {}
    for c, r in zip(data["counted"], data["refresh"]):
        known[int(c)] = int(r)
    ids = sorted(known)
    return np.array([known[b] - known[a] for a, b in zip(ids, ids[1:]) if b == a + 1])


def report(label, data):
    d, r = steps(data), intervals(data)
    half = np.mean(np.abs(d - .5) < .1)
    print(f"{label}: {rate(data):.2f} pictures/s, half steps {half:.1%}, "
          f"whole {np.mean(np.abs(d - 1) < .1):.1%}, repeated {np.mean(np.abs(d) < .1):.1%}, "
          f"backwards {np.sum(d < -.1)}, refreshes per picture "
          + ", ".join(f"{k}: {np.mean(r == k):.1%}" for k in np.unique(r)), flush=True)
    return half


def capture(name):
    raw = Path(name).read_bytes()
    size, w, h = np.frombuffer(raw[:12], "<i4")
    return np.frombuffer(raw[size:], "u1").reshape(abs(h), w, 4)[:, :, :3]


def line(text, key):
    return next(x for x in text.splitlines() if key in x)


def timing():
    for source, fps in (("p30.ts", 30000 / 1001), ("p24.ts", 24000 / 1001)):
        text = play(source, "vp=0", "run", "wait=2500", "trace=warm.csv", "wait=4000", "trace=off.csv", "on",
                    "wait=2000", "trace=warm.csv", "wait=6000", "trace=on.csv", "info", "wait=100")
        off, on = trace("off.csv"), trace("on.csv")
        assert report(source + " off", off) < .02
        assert report(source + " on", on) > .95
        print(line(text, "Frame interpolation"), "/", line(text, "drawn "))
        assert abs(rate(off) / fps - 1) < .02 and abs(rate(on) / fps / 2 - 1) < .03
        assert np.sum(steps(on) < -.1) == 0
        # A blend of two pictures would widen the bar, a warped one does not.
        p = position(on)
        whole = np.abs(p - np.rint(p)) < .1
        inside = (p > 3) & (p < PERIOD - 3)
        widths = [np.sqrt(12 * np.median(on["variance"][inside & m])) * W for m in (whole, ~whole)]
        print(f"bar width: source {widths[0]:.2f}, midpoint {widths[1]:.2f} of {BAR} pixels")
        assert abs(widths[0] - widths[1]) < .5
        (a, period), (b, _) = lag(off, fps), lag(on, fps)
        delay = (b - a + period / 2) % period - period / 2
        print(f"source pictures are {delay:.1f} ms later than without interpolation, half a frame is {500 / fps:.1f} ms")
        assert abs(delay - 500 / fps) < 9


def bypasses():
    for source, reason in (("p60.ts", "refresh rate"), ("i30.ts", "interlaced"), ("hdr.ts", "HDR")):
        text = play(source, "on", "run", "wait=2500", "info")
        print(source, line(text, "Frame interpolation"))
        assert f"off ({reason})" in text and "frames: 0" in text
    text = play("sdr10.ts", "on", "run", "wait=2500", "info")
    print("sdr10.ts", line(text, "Frame interpolation"))
    assert "Frame interpolation: on" in text


def stills():
    for scaling in (2, 6):  # Catmull-Rom, CNN Lite
        for size in ((960, 540), (1280, 720), (1920, 1080)):
            common = ("vp=0", f"upscaling={scaling}", "pause", "seek=40")
            images = ("dib={0}.dib", "snapshot={0}.snap", "step", "dib={0}1.dib", "step", "step", "dib={0}2.dib")
            play("p30.ts", *common, *(x.format("plain") for x in images), size=size)
            play("p30.ts", "on", *common, *(x.format("memc") for x in images), size=size)
            for name in ("{0}.dib", "{0}.snap", "{0}1.dib", "{0}2.dib"):
                a, b = capture(name.format("plain")), capture(name.format("memc"))
                assert a.std() > 2 and np.array_equal(a, b), (scaling, size, name)
            a, b = capture("memc.dib"), capture("memc1.dib")
            assert not np.array_equal(a, b)
    print("paused, stepped and snapshot pictures are identical to playback without interpolation")


def transitions():
    # Nothing may be interpolated across a seek, and the pictures may never go back after a pause.
    text = play("p30.ts", "on", "run", "wait=2500", "pause", "trace=a.csv", "wait=300", "dib=p.dib", "run", "wait=1500",
                "pause", "trace=b.csv", "seek=60", "run", "wait=1500", "pause", "trace=c.csv", "info", "off", "run",
                "wait=1000", "trace=d.csv", "on", "wait=1500", "trace=e.csv", "stop", "run", "wait=1500", "pause", "info")
    for name in "abc":
        data = trace(name + ".csv")
        d = steps(data)
        # The first entries repeat the paused picture.
        assert np.sum(d < -.1) == 0, (name, d)
        assert np.mean(np.abs(d - .5) < .1) > .8, (name, d)
    for x in text.splitlines():
        if "Frame interpolation" in x:
            print(x)
    print("pause, seek, stop and switching during playback keep the order")


def overload():
    # With too little time for both pictures the midpoints have to go first.
    for delay in (12, 20, 24, 28):
        slowed(delay)


def source_share(data):
    p = position(data)
    seconds = (data["ms"][-1] - data["ms"][0]) / 1000
    return np.sum(np.abs(p - np.rint(p)) < .1) / (seconds * 30000 / 1001)


def slowed(delay):
    text = play("p30.ts", "vp=0", "on", "run", "wait=2000", f"delay={delay}", "wait=1500", "trace=warm.csv", "wait=4000",
                "trace=slow.csv", "info", "delay=0", "wait=1500", "trace=warm.csv", "wait=2500", "trace=back.csv")
    slow = trace("slow.csv")
    report(f"{delay} ms per picture", slow)
    print(line(text, "Frame interpolation"), "/", line(text, "drawn "))
    assert np.sum(steps(slow) < -.1) == 0
    play("p30.ts", "vp=0", "run", "wait=2000", f"delay={delay}", "wait=1500", "trace=warm.csv", "wait=4000", "trace=off.csv")
    share, plain = source_share(slow), source_share(trace("off.csv"))
    print(f"source pictures shown: {share:.1%}, without interpolation {plain:.1%}")
    assert share > plain - .03
    assert report("recovered", trace("back.csv")) > .95


if __name__ == "__main__":
    PLAYBACK, RENDERER, LAV = (str(Path(p).resolve()) for p in sys.argv[1:4])
    wanted = sys.argv[4:] or ["registry", "bypasses", "stills", "transitions", "timing", "overload"]
    make_clips()
    for name in wanted:
        print("==", name, flush=True)
        if name == "registry":
            play("p30.ts", "registry")
        else:
            globals()[name]()
    print("PASS")
