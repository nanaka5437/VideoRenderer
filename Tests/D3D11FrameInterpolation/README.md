# D3D11 two-way frame interpolation probe

Standalone experiment, not linked into the renderer. Requires feature level 11
and R8_UNORM / R8G8_UNORM typed UAV stores. Build from an x64 Visual Studio
developer prompt in a scratch directory with the files from this folder.

```bat
cl /nologo /std:c++20 /MT /EHsc /O2 /W4 /D_CRT_SECURE_NO_WARNINGS memc.cpp
python prepare.py news.ts music.ts animation1.ts information.ts animation2.ts racing.ts
memc.exe
python score.py
python streamcheck.py news.ts music.ts animation2.ts racing.ts
```

Use Python with PyAV, NumPy and 188-byte interlaced 1080i TS recordings.
The scripts overwrite generated files in the current directory. Allow at
least 6 GB free. Run in a separate scratch folder to keep previous results.
memc.hlsl must be in the current directory. No COM registration required.

## Input and output

- `memc.exe --stream W H` reads tightly packed progressive 8-bit NV12
  source.nv12 and writes doubled.nv12 in the same format. Dimensions must
  be positive and even. For N inputs it outputs 2N-1 images at twice the
  input cadence, alternating original pictures with midpoints. The last
  picture is emitted once. No timestamps or audio are carried in raw NV12.
- `memc.exe --quality` runs only the pair files. The default also benchmarks.
  Each .pair is A,B,A,B,... and .mid contains one midpoint per pair. The
  GPU program does not read the .ref files. Output transfers are for testing.
- streamcheck.py validates identical input, translation by 8 pixels, a hard
  cut, bounds on a non-block-aligned frame, and preservation of every input
  picture. Each additional TS tests 91 consecutive inputs and 90 midpoints.

## Method

The GPU builds a four-level luma pyramid by 2x box reduction. Each 8x8 block
uses 16 bilinear samples and regularized absolute differences. A group reduces
both directional costs independently. The coarsest level searches every two
pixels up to +/-4 at 1/8 scale. Three refinements search +/-2 around a doubled
parent, also testing adjacent parents and zero. At the midpoint a second search
compares symmetric warps from the two flows and nearby displacements.
Bilinear sampling supports fractional positions. Disagreement and residuals
reduce the contribution of motion compensation where temporal averaging is
safer. A coarse 16x16 luma change detector selects the first picture above
36 code values mean absolute difference. It cannot tell on which side of a
cut the withheld reference belongs. No cadence detection, learned model,
decoder motion vectors or dedicated optical-flow hardware is used.

## Measurement

The included results use D3D11 compute shaders on an NVIDIA RTX
A4000 (driver 621.47). The source order matches the command above. Five
recordings are MPEG-2 and one is H.264. The third is 1920x1080i, others
1440x1080i. PyAV seeks by byte fraction (21%, 46%, 73%), skips startup,
deinterlaces with BWDIF send_field, and resizes to the seven dimensions
using bicubic interpolation. No UHD originals were used.

Step 1 uses fields 0,2 to predict 1 (29.97 to 59.94). Step 2 uses 0,4 to
predict 2 (14.985 to 29.97). These share a start, not independent samples.
Step 0 combines both. Each step has 18 examples per resolution. SSIM uses
non-overlapping 8x8 luma blocks (discard partial bottom rows). PSNR uses
peak 255 and full luma. Pooled PSNR converts the mean MSE to dB, frame PSNR
averages individual dB values. Noncut metrics exclude pairs whose full-size
endpoint luma MAE exceeds 36, independently of the subsampled GPU detector.
Wins are strict MSE improvements over simple averaging. These references
include broadcast compression and deinterlacing artifacts, not pristine
progressive video. The detector was added after examining these examples.

Per run and resolution, the 18 step-1 pairs reside on GPU. After 24 warmups,
20 batches of six are timed using disjoint-checked GPU timestamps. Then three
separate tests pace 90 inferences each at 30000/1001 per second. The same
timestamp statistics appear on each of the three load rows. WDDM engine
utilization is the Windows PDH sum for this process. A miss means completion
past the next scheduled tick. No decoding, upload, readback, display, audio
or CNN upscaling is included. GPU clocks are not locked. The results folder
combines three full runs using medians of the three timing statistics and of
the nine 3D engine load readings. Clock variation can reverse close rankings.
