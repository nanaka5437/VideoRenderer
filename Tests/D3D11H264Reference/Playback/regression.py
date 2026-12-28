"""Compare paused output from pre-CNN and CNN builds. Run in a scratch directory."""
from pathlib import Path
import subprocess
import sys

import numpy as np

from score_play import capture


def main(play, baseline, current, lav):
    def run(label, renderer, case, suite, width=1920, height=1080):
        clip = case if case in {"sdr10", "hdr10", "hlg"} else "chart4"
        prefix = f"{label}-{case}-"
        command = [play, renderer, lav, str(Path(clip + ".ts").resolve()),
                   str(width), str(height), "0", prefix, suite]
        result = subprocess.run(command, stdout=subprocess.PIPE, timeout=60)
        sys.stdout.buffer.write(result.stdout)
        result.check_returncode()
        if clip != "chart4" and b"renderer input 30313050" not in result.stdout:
            raise ValueError(f"{case}: expected P010 at the renderer input")

    for label, renderer in (("base", baseline), ("current", current)):
        for case in ("legacy", "vp", "dx9"):
            run(label, renderer, case, case)
        suite = "legacy" if label == "base" else "bypass"
        run(label, renderer, "reduce", suite, 640, 360)
        run(label, renderer, "same", suite, 960, 540)
        for case in ("sdr10", "hdr10", "hlg"):
            run(label, renderer, case, suite)
    run("current", current, "cnn", "cnn")
    verify()


def verify():
    cases = ["legacy", "vp", "dx9", "reduce", "same", "sdr10", "hdr10", "hlg", "cnn"]
    for case in cases:
        modes = list(range(6)) if case in ("legacy", "dx9") else [2]
        if case != "legacy":
            modes.extend(range(6, 12))
        unique = set()
        for mode in modes:
            img = capture(f"current-{case}-{mode}.dib")[:, :, :3]
            if img.std() < 2:
                raise ValueError(f"blank output: {case} {mode}")
            unique.add(img.tobytes())
            if mode >= 6 and case in ("vp", "cnn"):
                continue
            ref_case = "legacy" if case == "cnn" else case
            ref_mode = 2 if mode >= 6 else mode
            ref = capture(f"base-{ref_case}-{ref_mode}.dib")[:, :, :3]
            delta = np.abs(img.astype(np.int16) - ref)
            print(case, mode, "max", delta.max(), "mean", delta.mean())
            if delta.max() != 0:
                raise ValueError(f"unexpected output: {case} {mode}")
        if case in ("legacy", "dx9", "vp", "cnn") and len(unique) != (6 if case in ("legacy", "dx9") else 7):
            raise ValueError(f"missing distinct output in {case}")


if __name__ == "__main__":
    if len(sys.argv) != 5:
        raise SystemExit("regression.py play.exe baseline.ax candidate.ax LAV-x64-folder")
    main(*[str(Path(arg).resolve()) for arg in sys.argv[1:]])
