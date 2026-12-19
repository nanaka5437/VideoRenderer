"""Compare two builds of component.exe on moving places of progressive files and interlaced recordings.

python artifacts.py old.exe new.exe sheet.png file [file ...]

Takes up to 24 random moving places per file and withholds the picture in the middle. Prints for
both builds how much better than the average of both pictures they are, in dB of luma, where
  between   the withheld picture differs from both neighbors, so the motion can be judged
  repeated  it repeats a neighbor, as in animation and telecined film
and "torn", the mean amount in hundredths of an 8-bit step by which 16x16 blocks look like neither
picture, moved by up to 48 pixels, nor like a blend of both. The withheld pictures have some of it,
too, e.g. at the edges of moving objects. sheet.png shows the most torn place of the old build in
every file: first, withheld and second picture, average, old, new.

"+light" after the name of a build selects the search for slow GPUs. Needs PyTorch with CUDA in addition to the other scripts.
"""
from multiprocessing import Pool
from io import BytesIO
from pathlib import Path
import random
import subprocess
import sys
import zlib

import av
import numpy as np
from PIL import Image
import torch
import torch.nn.functional as F

from componentcheck import component

BLOCK, REACH, LIMIT = 8, 24, 2.5  # in pictures of half the size


def bgra(frame):
    return frame.reformat(format="bgra", src_colorspace="ITU709", dst_colorspace="ITU709",
                          src_color_range="MPEG", dst_color_range="JPEG").to_ndarray()


def fields(path, rng, count):
    with path.open("rb") as f:
        f.seek(int(path.stat().st_size * rng.uniform(.04, .96)) // 188 * 188)
        data = f.read(12 * 1024 ** 2)
    out = []
    with av.open(BytesIO(data), format="mpegts") as src:
        st = max(src.streams.video, key=lambda s: s.codec_context.width * s.codec_context.height)
        graph = None
        for i, frame in enumerate(src.decode(st)):
            if i < 10:
                continue
            if graph is None:
                graph = av.filter.Graph()
                graph.link_nodes(graph.add_buffer(template=frame), graph.add("bwdif", "mode=send_field:parity=auto:deint=all"),
                                 graph.add("buffersink"))
                graph.configure()
            graph.push(frame)
            while len(out) < count + 8:
                try:
                    out.append(graph.pull())
                except av.error.BlockingIOError:
                    break
            if len(out) == count + 8:
                break
    return out[8:]


def frames(path, rng, count):
    out = []
    with av.open(str(path)) as src:
        st = src.streams.video[0]
        st.thread_type = "AUTO"
        start = src.duration / 1e6 * rng.uniform(.04, .94)
        src.seek(int(start / st.time_base), stream=st)
        for frame in src.decode(st):
            if frame.pts is not None and frame.pts * st.time_base >= start:
                out.append(frame)
            if len(out) == count:
                break
    return out


def places(path, wanted=24):
    rng = random.Random(zlib.crc32(path.name.encode()))
    found = []
    for _ in range(3 * wanted):
        if len(found) == wanted:
            break
        try:
            seq = (fields if path.suffix.lower() == ".ts" else frames)(path, rng, 24)
        except (av.error.FFmpegError, IndexError):
            continue  # damaged or another format at this place
        small = [f.to_ndarray()[4:f.height:8, 4::8].astype("f") for f in (x.reformat(format="yuv420p") for x in seq)]

        def change(i, j):
            return np.abs(small[i] - small[j]).mean()

        good = [i for i in range(len(seq) - 2) if .8 < change(i, i + 2) < 30 and max(change(i, i + 1), change(i + 1, i + 2)) < 30]
        if good:
            i = rng.choice(good)
            found.append([bgra(f) for f in seq[i:i + 3]])
    return found


def luma(picture):
    p = torch.from_numpy(np.ascontiguousarray(picture[:, :, :3])).cuda().float()
    return 16 + 219 / 255 * (p @ torch.tensor([.0722, .7152, .2126], device="cuda"))


def blocks(x, n=16):
    return F.avg_pool2d(x[None, None], n)[0, 0]


def torn(a, b, out):
    a, b, out = (F.avg_pool2d(x[None, None], 2)[0, 0] for x in (a, b, out))
    cost = torch.stack([blocks((out - a - (b - a) * k).abs(), BLOCK) for k in (0, .25, .5, .75, 1)]).amin(0)
    y, x = (cost > LIMIT).nonzero(as_tuple=True)
    size = BLOCK + 2 * REACH
    for image in (a, b):
        image = F.pad(image[None, None], (REACH,) * 4, value=1e4)[0, 0].unfold(0, size, BLOCK).unfold(1, size, BLOCK)
        tiles = out.unfold(0, BLOCK, BLOCK).unfold(1, BLOCK, BLOCK)
        for k in range(0, len(y), 100):
            yy, xx = y[k:k + 100], x[k:k + 100]
            moved = image[yy, xx].unfold(1, BLOCK, 1).unfold(2, BLOCK, 1)
            best = (moved - tiles[yy, xx][:, None, None]).abs().mean((-1, -2)).flatten(1).amin(1)
            cost[yy, xx] = torch.minimum(cost[yy, xx], best)
    return (cost - LIMIT).clamp(min=0)


@torch.no_grad()
def compare(job):
    path, exes = job
    found = places(path)
    h, w = found[0][0].shape[:2]
    pictures = [p for a, _, b in found for p in (a, b)]
    results = zip(*([np.array(m) for i, m in enumerate(component(exe, pictures, w, h, subprocess.DEVNULL)) if i % 2 == 0] for exe in exes))
    error = np.zeros((2, 3))  # between, repeated: average, old, new
    count = np.zeros(2)
    tears = np.zeros(3)  # withheld, old, new
    worst = -1, None
    for (a, truth, b), outs in zip(found, results):
        la, lt, lb = (luma(p) for p in (a, truth, b))
        lo = [luma(o) for o in outs]
        near = torch.minimum(blocks((lt - la) ** 2), blocks((lt - lb) ** 2))
        far = blocks((la - lb) ** 2)
        for i, mask in enumerate(((far > 9) & (near > .1 * far), (far > 9) & (near < .03 * far))):
            count[i] += mask.sum().item()
            for j, x in enumerate(((la + lb) / 2, *lo)):
                error[i, j] += blocks((x - lt) ** 2)[mask].sum().item()
        maps = [torn(la, lb, x) for x in (lt, *lo)]
        tears += [100 * m.mean().item() / len(found) for m in maps]
        k = 256 // 16
        score = F.avg_pool2d(maps[1][None, None], k, 1)[0, 0]
        if score.max().item() > worst[0]:
            y, x = (16 * v for v in divmod(score.argmax().item(), score.shape[1]))
            row = [p[y:y + 256, x:x + 256, :3].astype("f") for p in (a, truth, b)]
            row += [(row[0] + row[2]) / 2] + [o[y:y + 256, x:x + 256] for o in outs]
            worst = score.max().item(), np.rint(np.hstack(row)).astype("u1")[:, :, ::-1]
    gain = np.where(count[:, None] > 200, 10 * np.log10(error[:, :1] / np.maximum(error[:, 1:], 1e-9)), np.nan)
    return f"{w}x{h}", len(found), gain, tears, worst[1]


def line(name, gain, tears):
    print(f"{name:34} between {gain[0, 0]:6.2f} {gain[0, 1]:6.2f}  repeated {gain[1, 0]:6.2f} {gain[1, 1]:6.2f}  "
          f"torn {tears[1]:6.2f} {tears[2]:6.2f}, withheld {tears[0]:6.2f}", flush=True)


if __name__ == "__main__":
    tools = [str(Path(p).resolve()) for p in sys.argv[1:3]]
    files = [Path(p) for p in sys.argv[4:]]
    gains, tearing, rows = [], [], []
    with Pool(min(4, len(files))) as pool:
        for path, (size, n, gain, tears, row) in zip(files, pool.imap(compare, [(p, tools) for p in files])):
            line(f"{path.name[:14]} {size} n={n}", gain, tears)
            gains.append(gain)
            tearing.append(tears)
            rows.append(row)
    line("mean", np.nanmean(gains, 0), np.mean(tearing, 0))
    Image.fromarray(np.vstack(rows)).save(sys.argv[3])
