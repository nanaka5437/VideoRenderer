"""Check the renderer's RGB interpolator and compare it with the NV12 experiment.

python componentcheck.py component.exe memc.exe [recording.ts fraction ...]

memc.exe must be the /DADAPTIVE build with memc.hlsl next to this script. Both programs see the
same pictures. All scores compare RGB with the withheld picture, so the experiment's NV12 result
goes through the same conversion as the originals. The experiment does not reject failed matches,
so the results differ where the component does. The pictures at one and two thirds are checked with
two withheld pictures in a row.
"""
from pathlib import Path
from io import BytesIO
import shutil
import subprocess
import sys
import tempfile

import av
import numpy as np

from prepare import nv12

HERE = Path(__file__).resolve().parent


def to_bgra(picture, w, h):
    frame = av.VideoFrame.from_ndarray(np.frombuffer(picture, "u1").reshape(h * 3 // 2, w), format="nv12")
    return frame.reformat(format="bgra", src_colorspace="ITU709", dst_colorspace="ITU709",
                          src_color_range="MPEG", dst_color_range="JPEG").to_ndarray()


def component(exe, pictures, w, h, output=None, positions=(.5,), pq=False):
    """Pictures at the positions between every two pictures as 8-bit BGR, unrounded. With pq the input is R10G10B10A2.
    "+light" after the name of the program selects the search for slow GPUs."""
    exe, *light = exe.split("+")
    with tempfile.TemporaryDirectory(dir=".") as tmp:
        src, dst = Path(tmp) / "in.bgra", Path(tmp) / "out.rgb10"
        with src.open("wb") as f:
            for p in pictures:
                f.write(p.tobytes())
        subprocess.run([exe, *light, *["pq"][:pq], str(w), str(h), str(src), str(dst), *map(str, positions)], check=True, stdout=output)
        packed = np.fromfile(dst, "<u4").reshape(-1, h, w)
        assert len(packed) == (len(pictures) - 1) * len(positions)
    for p in packed:
        yield np.stack([p >> 20 & 1023, p >> 10 & 1023, p & 1023], -1).astype("f") * (255 / 1023)


def experiment(exe, pictures, w, h):
    with tempfile.TemporaryDirectory(dir=".") as tmp:
        root = Path(tmp)
        (root / "source.nv12").write_bytes(b"".join(pictures))
        shutil.copyfile(HERE / "memc.hlsl", root / "memc.hlsl")
        subprocess.run([exe, "--stream", str(w), str(h)], cwd=root, check=True, stdout=subprocess.DEVNULL)
        size = w * h * 3 // 2
        with (root / "doubled.nv12").open("rb") as f:
            for i in range(len(pictures) - 1):
                f.seek((2 * i + 1) * size)
                yield to_bgra(f.read(size), w, h)[:, :, :3].astype("f")


def synthetic(exe):
    # Odd dimensions, not aligned to blocks or groups.
    h, w = 239, 427
    rng = np.random.default_rng(4321)
    base = np.repeat(np.repeat(rng.integers(40, 215, (h // 2 + 1, w // 2 + 1, 4), dtype="u1"), 2, 0), 2, 1)[:h, :w]
    base[:, :, 3] = 255

    def shift(n):
        return np.ascontiguousarray(np.roll(base, n, axis=1))

    black = np.zeros_like(base)
    a, b = shift(0), shift(8)
    mids = list(component(exe, [a, a, b, black, black], w, h))
    for name, got, want in (("still", mids[0], a), ("cut", mids[2], b), ("black", mids[3], black)):
        assert np.array_equal(np.rint(got), want[:, :, :3]), name
    crop = np.s_[16:h - 16, 24:-24]
    err = np.abs(mids[1][crop] - shift(4)[:, :, :3][crop].astype("f")).mean()
    blend = np.abs((a.astype("f") + b)[:, :, :3][crop] / 2 - shift(4)[:, :, :3][crop]).mean()
    print(f"translation by 8 pixels: interior MAE {err:.3f}, average of both pictures {blend:.3f}")
    assert err < 1
    places = .25, .5, .75
    for n, got in zip((2, 4, 6), component(exe, [a, b], w, h, positions=places)):
        err = np.abs(got[crop] - shift(n)[:, :, :3][crop].astype("f")).mean()
        print(f"  at {n / 8:.2f}: interior MAE {err:.3f}")
        assert err < 1
    # Long vectors are found with the coarsest level, so the texture has to be visible there.
    H, W = 544, 960
    large = np.repeat(np.repeat(rng.integers(40, 215, (H // 16, W // 16, 4), dtype="u1"), 16, 0), 16, 1)
    inner = np.s_[112:-112, 112:-112]
    for dx, dy in ((80, 0), (-48, 64), (96, -96)):
        moved = [np.ascontiguousarray(np.roll(large, (dy * n // 4, dx * n // 4), (0, 1))) for n in range(5)]
        got = component(exe, [moved[0], moved[4]], W, H, subprocess.DEVNULL, places)
        err = [np.abs(g[inner] - m[:, :, :3][inner].astype("f")).mean() for g, m in zip(got, moved[1:4])]
        print(f"translation by {dx}, {dy} pixels: interior MAE " + " ".join(f"{e:.3f}" for e in err))
        assert max(err) < 1
    # The cut is between the pictures at 0.4 and at 0.6.
    for got, want in zip(component(exe, [b, black], w, h, positions=(.2, .4, .6, .8)), (b, b, black, black)):
        assert np.array_equal(np.rint(got), want[:, :, :3]), "cut"


def pq_code(nits):
    y = (np.asarray(nits) / 10000) ** .1593017578125
    return np.rint(((.8359375 + 18.8515625 * y) / (1 + 18.6875 * y)) ** 78.84375 * 1023).astype("<u4")


def synthetic_pq(exe):
    h, w = 544, 960
    rng = np.random.default_rng(4321)

    def texture(low, high, size=16):
        codes = pq_code(np.exp(rng.uniform(np.log(low), np.log(high), (3, h // size, w // size))))
        r, g, b = np.repeat(np.repeat(codes, size, 1), size, 2)
        return 3 << 30 | b << 20 | g << 10 | r

    def bgr(p):
        return np.stack([p >> 20 & 1023, p >> 10 & 1023, p & 1023], -1).astype("f") * (255 / 1023)

    inner = np.s_[112:-112, 112:-112]
    # The second one is brighter than SDR white everywhere, like sunlit clouds. More contrast would count as a cut.
    for low, high in ((20, 200), (400, 1000)):
        base = texture(low, high)
        for dx, dy in ((8, 0), (80, 0), (-48, 64)):
            moved = [np.ascontiguousarray(np.roll(base, (dy * n // 4, dx * n // 4), (0, 1))) for n in range(5)]
            got = component(exe, [moved[0], moved[4]], w, h, subprocess.DEVNULL, (.25, .5, .75), True)
            err = [np.abs(g[inner] - bgr(m)[inner]).mean() for g, m in zip(got, moved[1:4])]
            print(f"PQ {low} to {high} nits, translation by {dx}, {dy} pixels: interior MAE " + " ".join(f"{e:.3f}" for e in err))
            assert max(err) < 1
    still, black = texture(.01, 10000), np.full((h, w), 3 << 30, "<u4")
    got = list(component(exe, [still, still, black], w, h, subprocess.DEVNULL, (.4, .6), True))
    for g, want in zip(got, (still, still, still, black)):
        assert np.abs(g - bgr(want)).max() < .26, "still or cut"  # one step of 10 bits
    # A fade is blended like gamma codes. The mean of two PQ codes would be darker.
    a, b = (np.full((h, w), pq_code(n) * 0x100401 | 3 << 30, "<u4") for n in (80, 120))
    got = next(component(exe, [a, b], w, h, subprocess.DEVNULL, (.5,), True))
    nits = np.interp(got.mean() * 1023 / 255, pq_code(np.arange(1, 400)), np.arange(1, 400))
    want = ((80 ** (1 / 2.2) + 120 ** (1 / 2.2)) / 2) ** 2.2
    print(f"PQ blend of 80 and 120 nits: {nits:.1f} nits, gamma {want:.1f}")
    assert abs(nits / want - 1) < .02


def decode(path, fraction, count=181):
    with path.open("rb") as f:
        f.seek(int(path.stat().st_size * fraction) // 188 * 188)
        buf = f.read(24 * 1024 ** 2)
    with av.open(BytesIO(buf), format="mpegts") as src:
        st = max(src.streams.video, key=lambda s: s.codec_context.width * s.codec_context.height)
        graph = av.filter.Graph()
        seq = []
        for i, frame in enumerate(src.decode(st)):
            if i < 10:
                continue
            if i == 10:
                graph.link_nodes(graph.add_buffer(template=frame),
                                 graph.add("bwdif", "mode=send_field:parity=auto:deint=all"),
                                 graph.add("buffersink"))
                graph.configure()
            graph.push(frame)
            while len(seq) < count + 8:
                try:
                    seq.append(graph.pull())
                except av.error.BlockingIOError:
                    break
            if len(seq) == count + 8:
                break
        pics = seq[8:]
        assert len(pics) == count
        w, h = pics[0].width, pics[0].height
        return w, h, [nv12(p, w, h) for p in pics]


def recorded(exe, memc, path, fraction):
    w, h, pictures = decode(path, fraction)
    rgb = [to_bgra(p, w, h) for p in pictures]
    errors = {"average": [], "experiment": [], "component": []}
    between, change = [], []
    results = zip(experiment(memc, pictures[::2], w, h), component(exe, rgb[::2], w, h))
    for i, (old, new) in enumerate(results):
        a, truth, b = (x[:, :, :3].astype("f") for x in rgb[2 * i:2 * i + 3])
        for name, img in (("average", (a + b) / 2), ("experiment", old), ("component", np.rint(new))):
            errors[name].append(np.mean((img - truth) ** 2))
        between.append(np.abs(new - old).mean())
        change.append(np.abs(a - b).mean())
    kept = np.array(change) < 36 * 255 / 219  # a cut costs the average more than all other pictures together
    errors = {k: np.array(v)[kept] for k, v in errors.items()}
    score = {k: 10 * np.log10(255 ** 2 / max(np.mean(v), 1e-12)) for k, v in errors.items()}
    better = int(np.sum(errors["component"] < errors["average"]))
    print(f"{path.name[:24]} {w}x{h}, {kept.sum()} midpoints without {np.sum(~kept)} cuts: RGB PSNR average {score['average']:.3f}, "
          f"experiment {score['experiment']:.3f}, component {score['component']:.3f}, "
          f"better than average {better}/{kept.sum()}, component vs experiment MAE {np.mean(between):.4f}", flush=True)
    thirds(exe, rgb, w, h)
    return score


def thirds(exe, rgb, w, h):
    names = "blend", "component", "component at the other third"
    errors = []
    results = component(exe, rgb[::3], w, h, positions=(1 / 3, 2 / 3))
    for i in range(0, len(rgb) - 3, 3):
        a, first, second, b = (x[:, :, :3].astype("f") for x in rgb[i:i + 4])
        one, two = np.rint(next(results)), np.rint(next(results))
        if np.abs(a - b).mean() < 36 * 255 / 219:
            errors.append([[np.mean((x - first) ** 2), np.mean((y - second) ** 2)]
                           for x, y in (((2 * a + b) / 3, (a + 2 * b) / 3), (one, two), (two, one))])
    score = 10 * np.log10(255 ** 2 / np.maximum(np.mean(errors, 0), 1e-12))
    print("  at 1/3 and 2/3: RGB PSNR " + ", ".join(f"{n} {s[0]:.3f} {s[1]:.3f}" for n, s in zip(names, score)), flush=True)


if __name__ == "__main__":
    exe, memc = (str(Path(p).resolve()) for p in sys.argv[1:3])
    for search in ("", "+light"):
        print("full search" if not search else "search for slow GPUs")
        synthetic(exe + search)
        synthetic_pq(exe + search)
    for path, fraction in zip(sys.argv[3::2], sys.argv[4::2]):
        recorded(exe, memc, Path(path), float(fraction))
