"""Check the displayed picture order, timing and exceptions of the renderer's frame interpolation.

python playbackcheck.py playback.exe renderer.ax LAV-x64-folder

A bright bar moves 8 of 1280 pixels per source frame, so its position in a back buffer tells which
point in time the picture shows: whole numbers are source frames, the others are generated pictures.
Needs a display of about 60 Hz that is switched on. Do not use the computer during the timing tests.
The tests with RTX Video HDR and passthrough need HDR switched on, "superres" an adapter with Super Resolution.
"""
from fractions import Fraction
from pathlib import Path
import re
import subprocess
import sys

import av
import numpy as np

W, H, STEP, BAR, FIRST, PERIOD = 1280, 720, 8, 48, 100, 130
HDR = "hdr=1", "rtx=1"
FILM, TV, FAST = Fraction(24000, 1001), Fraction(30000, 1001), Fraction(60000, 1001)


def picture(top, bottom=None):
    y = np.tile(np.linspace(30, 60, H, dtype="f")[:, None], (1, W))

    def bar(rows, pos):
        left = FIRST + STEP * (pos % PERIOD)
        x = np.arange(W) + .5
        edge = np.clip(x - left + .5, 0, 1) * np.clip(left + BAR - x + .5, 0, 1)
        rows += (225 - rows) * edge

    if bottom is None:
        bar(y, top)
    else:
        bar(y[::2], top)
        bar(y[1::2], bottom)
    yuv = np.full((H * 3 // 2, W), 128, "u1")
    yuv[:H] = np.rint(y)
    return yuv


def clip(name, rate, codec="libx264", pix="yuv420p", seconds=45, fields=None, bff=False, still=0, **options):
    """fields: bar position for each field"""
    path = Path(name)
    if path.exists():
        return
    with av.open(str(path.with_suffix(".tmp")), "w", format="mpegts") as out:
        stream = out.add_stream(codec, rate=rate)
        ctx = stream.codec_context
        ctx.width, ctx.height, ctx.pix_fmt, ctx.gop_size = W, H, pix, 15
        ctx.options = {k.replace("_", "-"): v for k, v in options.items()}
        order = av.filter.Graph()  # the encoder takes the field order from the frames
        source = order.add_buffer(width=W, height=H, format=av.VideoFormat(pix), time_base=1 / rate)
        order.link_nodes(source, order.add("setfield", "prog" if fields is None else "bff" if bff else "tff"), order.add("buffersink")).configure()
        for i in range(int(seconds * rate)):
            image = picture(i) if fields is None else picture(fields[2 * i + bff], fields[2 * i + 1 - bff])
            frame = av.VideoFrame.from_ndarray(image, format="yuv420p").reformat(format=pix)
            frame.pts, frame.time_base = i + i // 48 * still, 1 / rate
            order.push(frame)
            out.mux(stream.encode(order.pull()))
        out.mux(stream.encode(None))
    path.with_suffix(".tmp").replace(path)


def marked(name, frames):
    """MPEG-2 in interlaced video with marks for each frame: (bar position of the first field, of the second one, number of fields).
    Frames with a single position are marked as progressive, unless a fourth value tells. One that is shown for 3 fields repeats the first."""
    path = Path(name)
    if path.exists():
        return
    with av.open(str(path.with_suffix(".tmp")), "w", format="mpegts") as out:
        stream = out.add_stream("mpeg2video", rate=TV)
        ctx = stream.codec_context
        ctx.width, ctx.height, ctx.pix_fmt, ctx.gop_size, ctx.bit_rate = W, H, "yuv420p", 15, 40_000_000
        ctx.options = {"flags": "+ildct+ilme"}
        field, packets, begins = 0, [], []
        for i, (first, second, count, *mark) in enumerate(frames):
            bottom = field % 2
            frame = av.VideoFrame.from_ndarray(picture(*((second, first) if bottom else (first, second))), format="yuv420p")
            frame.pts, frame.time_base = i, 1 / TV
            packets += stream.encode(frame)
            begins.append((field, count, bottom, mark[0] if mark else first == second))
            field += count
        packets += stream.encode(None)
        assert len(packets) == len(begins)
        for packet, (begin, count, bottom, whole) in zip(packets, begins):
            data = bytearray(bytes(packet))
            at = data.index(b"\0\0\1\xb5")
            while data[at + 4] >> 4 != 8:  # the picture coding extension, the encoder sets the same marks for all frames
                at = data.index(b"\0\0\1\xb5", at + 4)
            data[at + 7] = data[at + 7] & 0x7c | (not bottom) << 7 | (count == 3) << 1 | whole  # top_field_first, repeat_first_field, chroma
            data[at + 8] = data[at + 8] & 0x7f | whole << 7  # progressive_frame
            new = av.Packet(bytes(data))
            new.stream, new.time_base, new.is_keyframe = stream, Fraction(1, 90000), packet.is_keyframe
            new.pts = new.dts = round(begin * 90000 / FAST)
            out.mux(new)
    path.with_suffix(".tmp").replace(path)


def alternating(seconds=60):
    """Whole film pictures, video, film in interlaced frames and whole pictures of 30 per second in turn, 3 seconds each."""
    frames, pos = [], 0
    for part in range(seconds // 3):
        kind = part % 4
        if kind == 0:
            frames += [(pos + i, pos + i, 3 - i % 2) for i in range(72)]
        elif kind == 1:
            frames += [(pos + i, pos + i + .5, 2) for i in range(90)]
        elif kind == 2:
            fields = [pos + n for n in range(72) for _ in range(3 - n % 2)]
            frames += [(a, b, 2) for a, b in zip(fields[::2], fields[1::2])]
        else:
            frames += [(pos + i, pos + i, 2) for i in range(90)]
        pos += (72, 90)[kind % 2]
    return frames


def switching(seconds=60):
    """Film of which some parts are sent as whole pictures for 3 and 2 fields and others in interlaced frames, as some encoders do."""
    rng, frames, n, whole = np.random.default_rng(1), [], 0, True
    while n < seconds * 24:
        if whole:
            length = int(rng.integers(4, 36))
            frames += [(m, m, 3 - m % 2, True) for m in range(n, n + length)]
        else:  # 4 pictures take 5 frames
            length = 4 * int(rng.integers(1, 7))
            fields = [m for m in range(n, n + length) for _ in range(3 - m % 2)]
            frames += [(a, b, 2, False) for a, b in zip(fields[::2], fields[1::2])]
        n, whole = n + length, not whole
    return frames


def edited(seconds=60):
    """Film with both rates and video in turn, 3 seconds each. The film begins at any field of its pattern."""
    fields, pos = [], 0
    for part in range(seconds // 3):
        kind = part % 4
        pattern = {0: (3, 2), 1: (2, 3), 2: (2,), 3: (1,)}[kind]
        begin, i = len(fields), 0
        while len(fields) < begin + 180:
            n = pattern[i % len(pattern)] - (part % 3 if i == 0 and kind < 2 else 0)
            fields += [pos] * max(n, 1)
            pos, i = pos + (.5 if kind == 3 else 1), i + 1
    return fields[:seconds * 60]


def make_clips():
    x264 = dict(preset="ultrafast", crf="10")
    clip("p30.ts", TV, **x264)
    clip("p24.ts", FILM, **x264)
    clip("p60.ts", FAST, **x264)
    clip("p25.ts", Fraction(25), seconds=15, **x264)
    clip("p50.ts", Fraction(50), seconds=15, **x264)
    clip("gaps.ts", FILM, seconds=20, still=12, **x264)  # half a second longer after every two seconds
    tff, bff = dict(x264_params="tff=1", **x264), dict(x264_params="bff=1", bff=True, **x264)
    clip("i30.ts", TV, fields=np.arange(2700) / 2, **tff)
    clip("film24.ts", TV, fields=[n for n in range(1100) for _ in range(3 - n % 2)], **tff)
    clip("film30.ts", TV, fields=[(n + 1) // 2 for n in range(2700)], **bff)  # the pictures begin with the later field of a frame
    clip("edited.ts", TV, seconds=59, fields=edited(), **tff)
    marked("soft24.ts", [(n, n, 3 - n % 2) for n in range(1080)])  # whole pictures that are shown for 3 and 2 fields
    marked("mixed.ts", alternating())
    marked("switching.ts", switching())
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


def lateness(data, fps):
    """Stream time minus content time of the source pictures in ms. Every picture is drawn half a refresh before its time."""
    p, period = position(data), 1000 / fps
    whole = (np.abs(p - np.rint(p)) < .1) & (p > 3) & (p < PERIOD - 3)
    turns = np.round((data["stream"] / period - p) / PERIOD)
    return np.median((data["stream"] - (p + turns * PERIOD) * period)[whole])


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


def film():
    # Film in interlaced video becomes as smooth as progressive film. It has to be found in the first second.
    # 3 + 2 fields are shown 1 field after the first of the longer pictures. The pictures of film30.ts begin 1 field before a frame.
    # Whole pictures with uneven times have to become even, with the same times as in interlaced frames.
    for source, fps, step, name, offset, *decoder in (("film24.ts", 24000 / 1001, .4, "24p", 1), ("film30.ts", 30000 / 1001, .5, "30p", -1),
                                                      ("film24.ts", 24000 / 1001, .4, "24p", 1, "native"),
                                                      ("soft24.ts", 24000 / 1001, .4, "24p", 1), ("soft24.ts", 24000 / 1001, .4, "24p", 1, "native")):
        text = play(source, *decoder, "vp=0", "run", "wait=2500", "trace=warm.csv", "wait=4000", "trace=off.csv", "on",
                    "wait=1500", "trace=warm.csv", "wait=17500", "trace=on.csv", "info", "wait=100")
        off, on = trace("off.csv"), trace("on.csv")
        assert report(source + " off", off, step) < .02 and np.sum(steps(off) < -.1) == 0  # else the field order is wrong
        assert report(source + " on", on, step) > .95
        assert np.mean(intervals(on) == 1) > .95 and np.sum(steps(on) < -.1) == 0
        gaps = np.diff(on["ms"])
        print(f"time between pictures: {np.percentile(gaps, 1):.1f} to {np.percentile(gaps, 99):.1f} ms")
        assert np.mean(np.abs(gaps - 1001 / 60) < 5) > .95
        print(line(text, "Frame interpolation"), "/", line(text, "drawn "), "/", line(text, "decoder textures"))
        textures, samples = (int(n) for n in line(text, "decoder textures").split()[2::2])
        assert textures == (samples if decoder else 0) and samples > 600
        assert f"film: {name}" in text and abs(rate(on) * step / fps - 1) < .03
        p = position(on)
        whole, inside = np.abs(p - np.rint(p)) < .1, (p > 3) & (p < PERIOD - 3)
        widths = [np.sqrt(12 * np.median(on["variance"][inside & m])) * W for m in (whole, ~whole)]
        late = lateness(on, fps) - offset * 1001 / 60
        print(f"bar width: source {widths[0]:.2f}, generated {widths[1]:.2f}, drawn {late:.1f} ms after their time")
        assert abs(widths[0] - BAR) < .5 and abs(widths[0] - widths[1]) < .5
        assert -11 < late < -5

    # Nothing may go back where film and video follow each other.
    for source in ("edited.ts", "mixed.ts"):
        text = play(source, "vp=0", "on", "run", "wait=1500", "trace=warm.csv", "wait=40000", "trace=edited.csv", "info")
        data = trace("edited.csv")
        d = steps(data)
        print(f"{source}: {rate(data):.2f} pictures/s, steps of .4 {np.mean(np.abs(d - .4) < .1):.1%}, .5 {np.mean(np.abs(d - .5) < .1):.1%}, "
              f"none {np.mean(np.abs(d) < .1):.1%}, backwards {np.sum(d < -.1)}, longest {d.max():.2f}")
        print(line(text, "Frame interpolation"), "/", line(text, "drawn "))
        # The first picture after an edit may consist of a single field and get lost.
        assert np.sum(d < -.1) == 0 and d.max() < 2.5 and np.mean(np.abs(d - .45) < .1) > .8


def detection():
    # On a slow GPU the comparison of the fields takes longer. The generated pictures must not get lost because of that, nor where
    # whole pictures and interlaced frames of the same film follow each other.
    for source, delay, time in (("film24.ts", 4, 8), ("film24.ts", 14, 8), ("soft24.ts", 14, 8),
                                ("switching.ts", 0, 30), ("switching.ts", 6, 15), ("switching.ts", 14, 30)):
        text = play(source, "native", "vp=0", f"readback={delay}", "on", "run", "wait=2500", "trace=warm.csv", "info", f"wait={time * 1000}", "trace=slow.csv", "info")
        data = trace("slow.csv")
        even = report(f"{source} comparison {delay} ms", data, .4)
        gaps = np.diff(data["ms"])
        waited = [int(x.split()[1]) for x in text.splitlines() if x.startswith("waited ")]
        skipped = [int(x.split("skipped: ")[1].split(",")[0]) for x in text.splitlines() if "skipped: " in x]
        print(f"generated pictures skipped: {skipped[0]} at the start, {skipped[1] - skipped[0]} later, "
              f"waited {waited[0]} times, then {waited[1] - waited[0]}, time between pictures {np.percentile(gaps, 1):.1f} to {np.percentile(gaps, 99):.1f} ms")
        assert even > .98 and np.sum(steps(data) < -.1) == 0 and np.mean(np.abs(gaps - 1001 / 60) < 5) > .98
        assert skipped[1] - skipped[0] <= 2
        # Frames that are whole pictures do not depend on the result.
        assert (waited[1] > waited[0]) == (source != "soft24.ts" and delay > 0)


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


def rotation():
    text = play("p30.ts", "prerotate", "pause", "info", "dib=before.dib")
    assert "VideoProcessor  : D3D11" in text, text
    play("p30.ts", "rotate=180", "pause", "dib=after.dib")
    play("p30.ts", "pause", "dib=normal.dib")
    expected = capture("after.dib")
    assert not np.array_equal(expected, capture("normal.dib"))
    np.testing.assert_array_equal(capture("before.dib"), expected)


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
    for name, switch in (("plain", "off"), ("memc", "on")):  # film is deinterlaced as usual
        play("film24.ts", "vp=0", switch, "run", "wait=800", "pause", "seek=40", f"dib={name}0.dib", "step", f"dib={name}1.dib", "step", "step",
             f"dib={name}2.dib", f"snapshot={name}.snap")
    for name in ("{0}0.dib", "{0}1.dib", "{0}2.dib", "{0}.snap"):
        a, b = (capture(name.format(x)).astype(int) for x in ("plain", "memc"))
        assert np.abs(a - b).max() <= 2, ("film24.ts", name)  # deinterlacing depends slightly on the pictures before
    # An HDR swap chain has more buffers.
    for name, switch in (("plain", "off"), ("memc", "on")):
        play("p30.ts", "vp=0", *HDR, switch, "pause", "seek=40", f"snapshot={name}.snap", *["step"] * 8, f"dib={name}.dib")
    for name in ("{0}.snap", "{0}.dib"):
        a, b = capture(name.format("plain")), capture(name.format("memc"))
        assert a.std() > 2 and np.array_equal(a, b), ("RTX Video HDR", name)
    print("paused, stepped and snapshot pictures are identical to playback without interpolation")


def procamp():
    play("p30.ts", "pause", "dib=neutral.dib")
    text = play("p30.ts", "brightness=45", "pause", "dib=bright.dib", "stop",
                "hardware=0", "hardware=1", "pause", "info", "dib=recreated.dib")
    assert "VideoProcessor  : D3D11" in text, text
    expected = capture("bright.dib")
    assert expected.mean() > capture("neutral.dib").mean()
    np.testing.assert_array_equal(capture("recreated.dib"), expected)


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
    # One more buffer, so that the film detection does not wait for the display.
    assert re.findall(r"^buffers (\d+)", text, re.M) == ["3", "2"]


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
        assert line(text, "buffers") == ("buffers 3" if options == ("hdr=0",) else "buffers 6")
    slowed("delay", 20, "p24.ts", 24000 / 1001, .4, HDR)


def subtitle_timing():
    for source, doubled in (("p30.ts", False), ("i30.ts", True)):
        text = play(source, "pause", "step", "step", "subtitleTiming", "info")
        flag, duration, hz = line(text, "Subtitle timing").split()[-3:]
        assert bool(int(flag)) == doubled, text
        assert abs(int(duration) - 10_000_000 / (FAST if doubled else TV)) <= 1, text
        display = line(text, "Display:")
        rate = display.split(" Hz")[0].split()[-1].rstrip("i")
        assert abs(float(hz) - float(rate)) < .001, text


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
    for source in ("p24.ts", "film24.ts", "soft24.ts"):
        play(source, "on", "run", "wait=1500", *commands)
        last = []
        for i in range(12):
            data = trace(f"h{i}.csv")
            assert np.sum(steps(data) < -.1) == 0, (source, i)
            last.append(position(data)[-1] % 1)
        print(source, "shown during a pause:", np.round(last, 2))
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
    slowed("delay", 8, "film24.ts", 24000 / 1001, .4)


def upstream():
    # Samples that come too late for the generated pictures have to be shown in time, not dropped.
    # 30 ms are too much even without interpolation, the delay adds up in both cases.
    for delay in (10, 20, 28):
        slowed("upstream", delay)
    for delay in (10, 20, 36):
        slowed("upstream", delay, "p24.ts", 24000 / 1001, .4)
    # Some film pictures need two samples within one refresh.
    for delay in (5, 10, 20):
        slowed("upstream", delay, "film24.ts", 24000 / 1001, .4)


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
    # Every picture is a source picture without interpolation, every other one if 5 are shown for 2. Deinterlaced film repeats them.
    expected = min(source_share(off, fps), 1) * (.5 if step == .4 and np.mean(np.abs(steps(slow) - step) < .1) > .5 else 1)
    print(f"source pictures shown: {source_share(slow, fps):.1%}, without interpolation {source_share(off, fps):.1%}, "
          f"dropped {both - first} and {first}, {late:.1f} ms later")
    assert source_share(slow, fps) > expected - .03 and both - first <= first + 2 and late < 5
    assert report("recovered", trace("back.csv"), step) > .95


if __name__ == "__main__":
    PLAYBACK, RENDERER, LAV = (str(Path(p).resolve()) for p in sys.argv[1:4])
    wanted = sys.argv[4:] or ["registry", "bypasses", "stills", "superres", "page", "transitions", "holds", "rates", "timing", "film", "detection",
                             "hdr", "overload", "upstream"]
    make_clips()
    for name in wanted:
        print("==", name, flush=True)
        if name == "registry":
            play("p30.ts", "registry")
        else:
            globals()[name]()
    print("PASS")
