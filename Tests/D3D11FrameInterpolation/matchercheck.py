"""Checks the film detection of CFieldMatcher with synthetic interlaced clips: the pictures have to come back exactly and evenly spaced.

matchercheck.py matcher.exe
"""
import os
import subprocess
import sys
import tempfile
from pathlib import Path

import numpy as np

EXE = str(Path(sys.argv[1]).resolve())
W, H = 640, 480
rng = np.random.default_rng(1)


def smooth(shape, size):
    """Noise without detail smaller than size."""
    f = np.fft.rfft2(rng.standard_normal(shape))
    y, x = np.fft.fftfreq(shape[0])[:, None], np.fft.rfftfreq(shape[1])
    n = np.fft.irfft2(f * np.exp(-((y**2 + x**2) * (size * 3) ** 2)), shape)
    return n / n.std()


SCENERY = np.clip(120 + 40 * smooth((H, 4 * W), 4) + 8 * smooth((H, 4 * W), 2), 20, 230)
CAPTION = np.zeros((H, W), bool)
CAPTION[400:440:4, 100:540] = CAPTION[400:440, 100:540:24] = True  # thin lines that do not move


def picture(time, speed=6, caption=True):
    """Planar picture at this time in fields of 1/60 s. The chroma planes tell the time, too."""
    x = int(round(time * speed)) % (3 * W)
    luma = SCENERY[:, x : x + W].copy()
    if caption:
        luma[CAPTION] = 235
    chroma = luma[::2] * 0.5 + 60
    return np.concatenate((luma, chroma)).round().astype("u1")


def lines(parity):
    """Lines of one field in the luma and in the chroma plane."""
    return np.r_[np.arange(parity, H, 2), np.arange(H + parity, H * 3 // 2, 2)]


def film(pattern, fields, phase=0, start=0):
    """Number of the film picture for each field."""
    period = [p for p, n in enumerate(pattern) for _ in range(n)]
    return [start + (f + phase) // len(period) * len(pattern) + period[(f + phase) % len(period)] for f in range(fields)]


def interlace(pictures, bff=False):
    """Frames from one picture for each field."""
    frames = []
    for a, b in zip(pictures[::2], pictures[1::2]):
        frame = np.empty_like(a)
        for field, p in ((bff, a), (not bff, b)):
            frame[lines(int(field))] = p[lines(int(field))]
        frames.append(frame)
    return np.array(frames)


def run(frames, bff=False, p010=False, marked=False):
    with tempfile.TemporaryDirectory() as folder:
        source, result = Path(folder, "in.yuv"), Path(folder, "out.yuv")
        (frames.astype("<u2") << 8 if p010 else frames).tofile(source)
        args = [EXE, "p010" if p010 else "nv12", "prog" if marked else "bff" if bff else "tff", W, H, source, result]
        p = subprocess.run([str(a) for a in args], capture_output=True, text=True)
        if p.returncode:
            sys.exit(f"{p.stdout}\n{p.stderr}")
        rows = np.array([[float(v) for v in line.split()] for line in p.stdout.splitlines()[: len(frames)]])
        woven = np.fromfile(result, "<u2" if p010 else "u1").reshape(-1, *frames.shape[1:])
    return rows, (woven >> 8).astype("u1") if p010 else woven


def combing(frames, first=0):
    """The same numbers as the shader, as reference."""
    luma = frames[:, :H].astype("i4")
    old, rows = np.zeros((H // 16, W // 16, 3)), [[0] * 4]
    for now, before in zip(luma[1:], luma[:-1]):
        row, values = [], []
        for parity, other in ((first, before), (1 - first, now)):
            y = np.arange(parity, H, 2)
            up, down = np.where(y > 0, y - 1, y + 1), np.where(y + 1 < H, y + 1, y - 1)
            a, b = now[y] - other[up], now[y] - other[down]
            v = np.where(a * b > 0, np.minimum(abs(a), abs(b)), 0)
            v = np.minimum(v, abs(now[y] - before[y]))[:, ::2]
            values.append(np.minimum(v.reshape(H // 16, 8, W // 16, 8).mean((1, 3)), 32))
        for i, v in enumerate(values):
            limit = np.dstack((old, values[0]))[:, :, i : i + 3].max(2) / 2 if i else old.max(2) / 2
            row += [(v > np.maximum(limit, t)).sum() for t in (2, 6)]
        old = np.dstack((old[:, :, 2], *values))
        rows.append(row)
    return np.array(rows)


def check(name, numbers, per_picture, fields, bff=False, p010=False, breaks=(), marked=False, **options):
    """numbers: film picture for each field, fields: expected number of fields of each picture or 0 for video.
    marked: all frames are marked as progressive."""
    make = lambda n: picture(n * per_picture, **options)
    frames = interlace([make(n) for n in numbers], bff)
    rows, woven = run(frames, bff, p010, marked)
    # Wrong marks must not hide a picture that is spread over two frames.
    whole = marked and all(a == b for a, b in zip(numbers[::2], numbers[1::2]))
    assert rows[10:, 8].all() if whole else not rows[12:, 8].any(), f"{name}: whole pictures"
    assert marked or not rows[:, 8].any(), f"{name}: whole pictures without marks"
    wrong = abs(rows[:, :4] - combing(frames, int(bff))).max()
    assert wrong <= 1, f"{name}: the block counts differ by {wrong}"  # rounding
    locked = rows[:, 4] > 0
    if not fields:
        assert not locked.any(), f"{name}: {locked.sum()} frames taken for film"
        print(f"{name}: {len(frames)} frames, no film")
        return
    # Every picture that is marked as clean is the original one. None is shown twice or left out while the pattern lasts.
    ready = np.flatnonzero(rows[:, 5] > 0)
    shown, times, bad = [], [], 0
    for i, w in zip(ready, woven):
        n = numbers[2 * i] if rows[i, 5] == 1 else numbers[2 * i - 1]
        if rows[i, 6]:
            assert (w == make(n)).all(), f"{name}: the picture of frame {i} is wrong"
        else:
            bad += 1
        shown.append(n)
        times.append(2 * i + rows[i, 7])
    first = int(np.flatnonzero(locked)[0])
    for a, b in zip([0, *breaks], [*breaks, len(frames)]):
        begin = a + int(np.flatnonzero(~locked[a:b])[-1]) + 1  # the pattern is not found at once, also after an edit
        assert begin - a < 12, f"{name}: the pattern was found only after {begin - a} frames"
        part = [(n, t) for i, n, t in zip(ready, shown, times) if begin <= i < b]
        n, t = np.array(part).T
        assert (np.diff(n) == 1).all(), f"{name}: wrong order {n}"
        assert np.allclose(np.diff(t), fields), f"{name}: uneven times {t}"
        starts = np.array([numbers.index(k) for k in n])
        assert ((t >= starts) & (t <= starts + 1)).all(), f"{name}: wrong time"
    unlocked = int((~locked[first:]).sum())
    assert bad <= 2 * len(breaks) and (breaks or not unlocked), f"{name}: {bad} rejected, {unlocked} frames without film"
    print(f"{name}: {len(frames)} frames, film after {first}, {len(ready)} pictures, {bad} rejected, {unlocked} frames without film later")


F = 120
for phase in range(5):
    check(f"24p phase {phase}", film((3, 2), F, phase), 2.5, 2.5, bff=phase == 1, p010=phase == 2)
for phase in range(2):
    check(f"30p phase {phase}", film((2,), F, phase), 2, 2, bff=phase == 0, p010=phase == 1)
for phase in range(5):
    check(f"24p phase {phase}, wrong marks", film((3, 2), F, phase), 2.5, 2.5, marked=True)
check("30p phase 1, wrong marks", film((2,), F, 1), 2, 2, marked=True)
check("30p phase 0, marked as progressive", film((2,), F, 0), 2, 2, marked=True)
check("60i", list(range(F)), 1, 0)
check("60i slow", list(range(F)), 1, 0, speed=1, caption=False)
still = interlace([picture(0)] * F)
rows, _ = run(still)
assert not rows[:, :7].any(), "still picture"
for phase in range(1, 5):
    cut = film((3, 2), F, 0)
    check(f"24p edit {phase}", cut + film((3, 2), F, phase, cut[-1] + 200), 2.5, 2.5, breaks=[F // 2])
mixed = film((3, 2), F) + [500 + f for f in range(F)]
frames = interlace([picture(n * 2.5) for n in mixed])
rows, woven = run(frames)
ready = np.flatnonzero(rows[:, 5] > 0)
assert rows[F // 2 - 5 : F // 2, 4].all() and not rows[F // 2 + 4 :, 4].any(), "film to video"
assert not rows[F // 2 + 1 :, 6].any(), "a combed picture was accepted"
print("film to 60i: released after", int((rows[F // 2 :, 4] > 0).sum()), "frames")
print("OK")
