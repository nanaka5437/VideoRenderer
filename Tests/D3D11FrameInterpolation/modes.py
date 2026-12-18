"""Compare the modes of the experiment with withheld pictures of an interlaced recording.

python modes.py memc.exe recording.ts fraction name

Prints luma PSNR and SSIM of the midpoints without cuts and writes name.png with the three places
where the adaptive picture is worst compared with the average. Columns: first picture, withheld
picture, second picture, average, adaptive, tracked. memc.exe must be the /DADAPTIVE build.
"""
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

import numpy as np
from PIL import Image

from componentcheck import decode, to_bgra, HERE

MODES = {"adaptive": [], "temporal": ["--temporal", "30"], "regional": ["--regional", "30"], "tracked": ["--tracked", "30"]}


def ssim(a, b):
    h, w = a.shape[0] // 8 * 8, a.shape[1] // 8 * 8
    a, b = (x[:h, :w].reshape(h // 8, 8, w // 8, 8).astype("f8") for x in (a, b))
    ma, mb = a.mean((1, 3)), b.mean((1, 3))
    va, vb = (a * a).mean((1, 3)) - ma * ma, (b * b).mean((1, 3)) - mb * mb
    cov = (a * b).mean((1, 3)) - ma * mb
    return (((2 * ma * mb + 6.5025) * (2 * cov + 58.5225)) / ((ma * ma + mb * mb + 6.5025) * (va + vb + 58.5225))).mean()


exe, path, fraction, name = str(Path(sys.argv[1]).resolve()), Path(sys.argv[2]), float(sys.argv[3]), sys.argv[4]
w, h, pics = decode(path, fraction)
size = w * h * 3 // 2
luma = [np.frombuffer(p, "u1")[:w * h].reshape(h, w) for p in pics]
n = len(pics) // 2
out = {}
with tempfile.TemporaryDirectory(dir=".") as tmp:
    root = Path(tmp)
    (root / "source.nv12").write_bytes(b"".join(pics[::2]))
    shutil.copyfile(HERE / "memc.hlsl", root / "memc.hlsl")
    for mode, args in MODES.items():
        subprocess.run([exe, *args, "--stream", str(w), str(h)], cwd=root, check=True, stdout=subprocess.DEVNULL)
        data = np.fromfile(root / "doubled.nv12", "u1").reshape(-1, size)
        out[mode] = data[1::2].copy()
        del data
rows = []
for i in range(n):
    a, t, b = luma[2 * i], luma[2 * i + 1], luma[2 * i + 2]
    fa, fb = a.astype("f"), b.astype("f")
    cand = {"hold": a, "average": (fa + fb) / 2, **{m: out[m][i][:w * h].reshape(h, w) for m in MODES}}
    mse = [np.mean((c.astype("f") - t) ** 2) for c in cand.values()]
    sim = [ssim(c, t) for c in cand.values()]
    rows.append([np.abs(fa - fb).mean(), np.abs(fa - t).mean(), np.abs(fb - t).mean(), *mse, *sim])
rows = np.array(rows)
kept = rows[:, 0] < 36
moving = kept & (rows[:, 0] > 0.8)
# Pictures that repeat one neighbour: animation on twos and threes or telecine.
stepped = moving & (np.minimum(rows[:, 1], rows[:, 2]) < 0.25 * rows[:, 0])
names = ["hold", "average", *MODES]
print(f"{name} {w}x{h} cuts {np.sum(~kept)} moving {moving.sum()} stepped {stepped.sum()} | PSNR "
      + " ".join(f"{k} {10 * np.log10(65025 / max(rows[kept, 3 + j].mean(), 1e-9)):.2f}" for j, k in enumerate(names)) + " | SSIM "
      + " ".join(f"{k} {rows[kept, 9 + j].mean():.4f}" for j, k in enumerate(names)), flush=True)

# The place where the adaptive picture is worst compared with the average, in the three worst pictures.
score = np.where(kept, rows[:, 5] - rows[:, 4], -1e9)
tiles = []
for i in np.argsort(-score)[:3]:
    t = luma[2 * i + 1].astype("f")
    avg = (luma[2 * i].astype("f") + luma[2 * i + 2]) / 2
    e = (out["adaptive"][i][:w * h].reshape(h, w).astype("f") - t) ** 2 - (avg - t) ** 2
    s = 320
    blocks = e[:h // 40 * 40, :w // 40 * 40].reshape(h // 40, 40, w // 40, 40).mean((1, 3))
    c = np.cumsum(np.cumsum(np.pad(blocks, ((1, 0), (1, 0))), 0), 1)
    sums = c[8:, 8:] - c[:-8, 8:] - c[8:, :-8] + c[:-8, :-8]
    y, x = (v * 40 for v in np.unravel_index(sums.argmax(), sums.shape))

    def rgb(p):
        return to_bgra(p, w, h)[y:y + s, x:x + s, 2::-1].astype("f")

    pa, pt, pb = rgb(pics[2 * i]), rgb(pics[2 * i + 1]), rgb(pics[2 * i + 2])
    tiles.append(np.hstack([pa, pt, pb, (pa + pb) / 2, rgb(out["adaptive"][i].tobytes()), rgb(out["tracked"][i].tobytes())]))
Image.fromarray(np.clip(np.vstack(tiles), 0, 255).astype("u1")).save(name + ".png")
