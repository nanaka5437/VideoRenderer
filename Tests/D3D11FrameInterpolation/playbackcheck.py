"""Check the displayed picture order, timing and exceptions of the renderer's frame interpolation.

python playbackcheck.py playback.exe renderer.ax LAV-x64-folder

A bright bar moves 8 of 1280 pixels per source frame, so its position in a back buffer tells which
point in time the picture shows: whole numbers are source frames, the others are generated pictures.
Needs a display of about 60 Hz that is switched on. Do not use the computer during the timing tests.
The tests with RTX Video HDR and passthrough need HDR switched on, "superres" an adapter with Super Resolution.
"""
from fractions import Fraction
from pathlib import Path
import subprocess
import sys

import av
import numpy as np

W, H, STEP, BAR, FIRST, PERIOD = 1280, 720, 8, 48, 100, 130
HDR = "hdr=1", "rtx=1"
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


def clip(name, rate, codec="libx264", pix="yuv420p", seconds=45, fields=False, still=0, **options):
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
            frame.pts, frame.time_base = i + i // 48 * still, 1 / rate
            out.mux(stream.encode(frame))
        out.mux(stream.encode(None))
    path.with_suffix(".tmp").replace(path)


def make_clips():
    x264 = dict(preset="ultrafast", crf="10")
    clip("p30.ts", TV, **x264)
    clip("p24.ts", FILM, **x264)
    clip("p60.ts", FAST, **x264)
    clip("p25.ts", Fraction(25), seconds=15, **x264)
    clip("p50.ts", Fraction(50), seconds=15, **x264)
    clip("gaps.ts", FILM, seconds=20, still=12, **x264)  # half a second longer after every two seconds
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


def blended(data):
    """Pictures that show the bar twice. That is right where it jumps back, because there is no motion to follow."""
    return np.sqrt(12 * data["variance"]) * W > 2 * BAR


def steps(data):
    """Advance between consecutive pictures in source frames, without the jump back of the bar."""
    p = position(data)
    d = (np.diff(p) + PERIOD / 2) % PERIOD - PERIOD / 2
    ok = (np.abs(p[1:] - PERIOD / 2) < PERIOD / 2 - 3) & (np.abs(p[:-1] - PERIOD / 2) < PERIOD / 2 - 3)
    wide = blended(data)
    return d[ok & ~wide[1:] & ~wide[:-1]]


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


def later(on, off, fps):
    """How much later the source pictures of one trace are shown than those of another one in ms."""
    (a, period), (b, _) = lag(off, fps), lag(on, fps)
    return (b - a + period / 2) % period - period / 2


def intervals(data):
    """Display refreshes between consecutive presents, from DXGI."""
    known = {}
    for c, r in zip(data["counted"], data["refresh"]):
        known[int(c)] = int(r)
    ids = sorted(known)
    return np.array([known[b] - known[a] for a, b in zip(ids, ids[1:]) if b == a + 1])


def report(label, data, step=.5):
    """Share of the pictures that advance by the given part of a source frame."""
    d, r = steps(data), intervals(data)
    even = np.mean(np.abs(d - step) < .1)
    print(f"{label}: {rate(data):.2f} pictures/s, steps of {step} {even:.1%}, "
          f"whole {np.mean(np.abs(d - 1) < .1):.1%}, repeated {np.mean(np.abs(d) < .1):.1%}, "
          f"backwards {np.sum(d < -.1)}, refreshes per picture "
          + ", ".join(f"{k}: {np.mean(r == k):.1%}" for k in np.unique(r)), flush=True)
    assert np.mean(blended(data)) < .02
    return even


def capture(name):
    raw = Path(name).read_bytes()
    size, w, h = np.frombuffer(raw[:12], "<i4")
    return np.frombuffer(raw[size:], "u1").reshape(abs(h), w, 4)[:, :, :3]


def line(text, key):
    return next(x for x in text.splitlines() if key in x)


def timing():
    for source, fps, step in (("p30.ts", 30000 / 1001, .5), ("p24.ts", 24000 / 1001, .4)):
        text = play(source, "vp=0", "run", "wait=2500", "trace=warm.csv", "wait=4000", "trace=off.csv", "on",
                    "wait=2000", "trace=warm.csv", "wait=20000", "trace=on.csv", "info", "wait=100")  # all display phases
        off, on = trace("off.csv"), trace("on.csv")
        assert report(source + " off", off, step) < .02
        assert report(source + " on", on, step) > .95
        assert np.mean(intervals(on) == 1) > .95
        print(line(text, "Frame interpolation"), "/", line(text, "drawn "))
        assert abs(rate(off) / fps - 1) < .02 and abs(rate(on) * step / fps - 1) < .03
        assert np.sum(steps(on) < -.1) == 0
        # A blend of two pictures would widen the bar, a warped one does not.
        p = position(on)
        whole = np.abs(p - np.rint(p)) < .1
        inside = (p > 3) & (p < PERIOD - 3)
        widths = [np.sqrt(12 * np.median(on["variance"][inside & m])) * W for m in (whole, ~whole)]
        print(f"bar width: source {widths[0]:.2f}, generated {widths[1]:.2f} of {BAR} pixels")
        assert abs(widths[0] - widths[1]) < .5
        delay = later(on, off, fps)
        print(f"source pictures are {delay:.1f} ms later than without interpolation, half a frame is {500 / fps:.1f} ms")
        assert abs(delay) < 2


def rates():
    for source, step in (("p25.ts", 5 / 12), ("p50.ts", 5 / 6)):
        text = play(source, "on", "run", "wait=2500", "trace=warm.csv", "wait=8000", "trace=rate.csv", "info")
        data = trace("rate.csv")
        assert report(source, data, round(step, 3)) > .95 and np.sum(steps(data) < -.1) == 0
        print(line(text, "Frame interpolation"), "/", line(text, "drawn "))
        assert np.mean(intervals(data) == 1) > .95


def bypasses():
    for source, reason in (("p60.ts", "refresh rate"), ("i30.ts", "interlaced")):
        text = play(source, "on", "run", "wait=2500", "info")
        print(source, line(text, "Frame interpolation"))
        assert f"off ({reason})" in text and "frames: 0" in text
    for source in ("sdr10.ts", "hdr.ts"):
        text = play(source, "on", "run", "wait=2500", "info")
        print(source, line(text, "Frame interpolation"))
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
    # An HDR swap chain has more buffers, displayedImage returns an older one.
    for name, switch in (("plain", "off"), ("memc", "on")):
        play("p30.ts", "vp=0", *HDR, switch, "pause", "seek=40", f"snapshot={name}.snap", *["step"] * 8, f"dib={name}.dib")
    for name in ("{0}.snap", "{0}.dib"):
        a, b = capture(name.format("plain")), capture(name.format("memc"))
        assert a.std() > 2 and np.array_equal(a, b), ("RTX Video HDR", name)
    print("paused, stepped and snapshot pictures are identical to playback without interpolation")


def superres():
    # The video processor scales while nothing can be interpolated, and shaders do it otherwise.
    for source, scaler in (("i30.ts", 1), ("p24.ts", 0)):
        for name, commands in (("memc", ("vp=1", "on")), ("vp", ("vp=1", "off")), ("shader", ("vp=0", "off"))):
            play(source, "superres=3", *commands, "run", "wait=1500", "pause", "seek=40", f"dib={name}.dib", size=(1920, 1080))
        memc, vp, shader = (capture(f"{n}.dib").astype(int) for n in ("memc", "vp", "shader"))
        assert np.abs(vp - shader).max() > 4
        assert np.abs(memc - (vp if scaler else shader)).max() <= 1, source  # Super Resolution varies by 1
    # Switching in both directions during playback, without the long delay.
    text = play("p24.ts", "vp=1", "superres=3", "run", "wait=1500", "on", "wait=700", "trace=warm.csv", "wait=2000", "trace=on.csv",
                "info", "off", "wait=1000", "info")
    assert report("switched on with VP scaling", trace("on.csv"), .4) > .95
    print("scaled by the video processor if interlaced, by shaders if interpolated")


def hdr():
    for name, source, fps, step, options in (("RTX Video HDR", "p24.ts", 24000 / 1001, .4, HDR), ("RTX Video HDR", "p30.ts", 30000 / 1001, .5, HDR),
                                             ("HDR10 passthrough", "hdr.ts", 30000 / 1001, .5, ("hdr=1",)),
                                             ("HDR10 to SDR", "hdr.ts", 30000 / 1001, .5, ("hdr=0",))):
        text = play(source, *options, "run", "wait=1500", "trace=warm.csv", "wait=1500", "trace=off.csv", "on", "wait=1000",
                    "trace=warm.csv", "wait=2500", "trace=on.csv", "info", "pause", "dib=hdr.dib")
        off, on = trace("off.csv"), trace("on.csv")
        white = capture("hdr.dib").max()
        assert (white < 200) == (options == HDR), "is HDR switched on?"  # SDR white becomes about 0.64
        assert report(f"{name}, {source}", on, step) > .95 and np.sum(steps(on) < -.1) == 0
        p = position(on)
        whole, inside = np.abs(p - np.rint(p)) < .1, (p > 3) & (p < PERIOD - 3)
        widths = [np.sqrt(12 * np.median(on["variance"][inside & m])) * W for m in (whole, ~whole)]
        delay = later(on, off, fps)
        print(f"bar width: source {widths[0]:.2f}, generated {widths[1]:.2f}, brightest code {white}, source pictures {delay:.1f} ms later")
        print(line(text, "Frame interpolation"), "/", line(text, "drawn "))
        assert abs(widths[0] - widths[1]) < .5 and abs(delay) < 2
    slowed("delay", 20, "p24.ts", 24000 / 1001, .4, HDR)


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


def holds():
    # A still has to show a source picture, whether it is a pause or a gap between the time stamps.
    commands = [c for i in range(12) for c in ("run", f"wait={1000 + 37 * i}", "pause", "wait=150", f"trace=h{i}.csv")]
    play("p24.ts", "on", "run", "wait=1500", *commands)
    last = []
    for i in range(12):
        data = trace(f"h{i}.csv")
        assert np.sum(steps(data) < -.1) == 0, i
        last.append(position(data)[-1] % 1)
    print("shown during a pause:", np.round(last, 2))
    assert np.all(np.abs(np.array(last) - np.rint(last)) < .1)

    play("gaps.ts", "on", "run", "wait=2500", "trace=warm.csv", "wait=12000", "trace=gaps.csv")
    data = trace("gaps.csv")
    report("gaps.ts", data, .4)
    held = np.flatnonzero(np.diff(data["ms"]) > 300)
    p = position(data)[held] % 1
    print("shown during a gap:", np.round(p, 2))
    assert len(held) >= 4 and np.all(np.abs(p - np.rint(p)) < .1) and np.sum(steps(data) < -.1) == 0


def page():
    # The settings page switches the interpolation on during playback.
    text = play("p30.ts", "run", "wait=1500", "page=page.dib", "wait=2500", "trace=warm.csv", "wait=3000", "trace=page.csv", "info")
    print(line(text, "settings page"), "/", line(text, "Frame interpolation"))
    assert report("switched on in the settings page", trace("page.csv")) > .95


def overload():
    # With too little time for all pictures the generated ones have to go first.
    for delay in (12, 20, 24, 28):
        slowed("delay", delay)
    for delay in (8, 14, 20, 34):
        slowed("delay", delay, "p24.ts", 24000 / 1001, .4)


def upstream():
    # Samples that come too late for the generated pictures have to be shown in time, not dropped.
    # 30 ms are too much even without interpolation, the delay adds up in both cases.
    for delay in (10, 20, 28):
        slowed("upstream", delay)
    for delay in (10, 20, 36):
        slowed("upstream", delay, "p24.ts", 24000 / 1001, .4)


def source_share(data, fps):
    p = position(data)
    seconds = (data["ms"][-1] - data["ms"][0]) / 1000
    return np.sum(np.abs(p - np.rint(p)) < .1) / (seconds * fps)


def slowed(where, delay, source="p30.ts", fps=30000 / 1001, step=.5, options=()):
    measure = "wait=1500", "trace=warm.csv", "wait=4000"
    text = play(source, "vp=0", *options, "run", "wait=2000", f"{where}={delay}", *measure, "trace=off.csv", "info",
                "on", *measure, "trace=slow.csv", "info", f"{where}=0", *measure, "trace=back.csv")
    off, slow = trace("off.csv"), trace("slow.csv")
    report(f"{source} {where} {delay} ms", slow, step)
    print(line(text, "Frame interpolation"))
    assert np.sum(steps(slow) < -.1) == 0
    first, both = (int(x.split()[-1]) for x in text.splitlines() if x.startswith("drawn "))
    late = later(slow[-60:], off[-60:], fps)  # delays add up, look at the end
    # Every picture is a source picture without interpolation, every other one if 5 are shown for 2.
    expected = source_share(off, fps) * (.5 if step == .4 and np.mean(np.abs(steps(slow) - step) < .1) > .5 else 1)
    print(f"source pictures shown: {source_share(slow, fps):.1%}, without interpolation {source_share(off, fps):.1%}, "
          f"dropped {both - first} and {first}, {late:.1f} ms later")
    assert source_share(slow, fps) > expected - .03 and both - first <= first + 2 and late < 5
    assert report("recovered", trace("back.csv"), step) > .95


if __name__ == "__main__":
    PLAYBACK, RENDERER, LAV = (str(Path(p).resolve()) for p in sys.argv[1:4])
    wanted = sys.argv[4:] or ["registry", "bypasses", "stills", "superres", "page", "transitions", "holds", "rates", "timing", "hdr",
                             "overload", "upstream"]
    make_clips()
    for name in wanted:
        print("==", name, flush=True)
        if name == "registry":
            play("p30.ts", "registry")
        else:
            globals()[name]()
    print("PASS")
