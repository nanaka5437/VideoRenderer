"""Run against a build with /DADAPTIVE or /DADAPTIVE_STRONG."""
from pathlib import Path
import numpy as np
from streamcheck import run, synthetic


def mixed(exe):
    # The left half translates and the right half is unrelated noise.
    # Keep the mean change below the scene-cut threshold.
    h, w = 480, 720
    rng = np.random.default_rng(500)
    a, b = rng.integers(64, 192, (2, h, w), dtype='u1')
    b[:, :w//2] = np.roll(a, 8, axis=1)[:, :w//2]
    uv = bytes([128]) * (w*h//2)
    frames = [x.tobytes()+uv for x in (a, b, a)]
    moving = np.s_[32:-32, 40:w//2-40]
    noisy = np.s_[32:-32, w//2+40:-40]
    expected = np.roll(a, 4, axis=1)
    blend = (a.astype('f')+b)/2
    for mid in run(exe, frames, w, h):
        y = mid[:h].astype('f')
        err = np.abs(y[moving]-expected[moving]).mean()
        deviation = np.abs(y[noisy]-blend[noisy]).mean()
        print("translation MAE", err, "noise deviation from average", deviation)
        assert err < 5
        assert deviation < 10
        assert np.all(mid[h:] == 128)


if __name__ == '__main__':
    exe = str(Path('memc.exe').resolve())
    synthetic(exe)
    mixed(exe)
