# D3D11 H.264 external reference probe

Run in an x64 Visual Studio developer command prompt from the repository root.
Use a writable build directory. No renderer registration or third-party codecs are needed.

```bat
cl /nologo /std:c++17 /EHsc /W4 /O2 Tests\D3D11H264Reference\probe.cpp /link d3d11.lib dxguid.lib
probe.exe
probe.exe --stress
probe.exe --cold
```

Exit 0 means every tested Y sample matched. Exit 1 indicates a mismatch,
and 2 indicates setup, API or argument failure. The cold test deliberately
omits reference registration and is expected to fail on the tested system.

## Method

Use hardware D3D11 H.264 VLD NoFGT, ConfigBitstreamRaw 2, CAVLC and a
three-slice NV12 texture array. Decode constant Y=128 IDR and non-IDR I
pictures once into slices 0 and 1. For each test, overwrite both with
CopySubresourceRegion from two separate synthetic NV12 textures on the
same device. Wait for a D3D11 event query before DecoderBeginFrame.
No input pixels are encoded into the compressed data. Decode one
non-reference B picture into slice 2 with explicit weights, zero residual
and deblocking off. Reuse the same picture parameters for independent
trials. Read back the output and compare every Y sample against

    clamp(((a*A(x,y) + b*B(min(x+dx,W-1),y) + 16) >> 5) + bias, 0, 255)

The first three cases hold the slice fixed and change A then B. The last
two check signed weights with offset and one-pixel motion compensation.
Stress mode varies the two patterns on every trial for 100 submissions.

## Observations on NVIDIA RTX A4000, Windows driver 32.0.16.2147

256 x 256 NV12, x64 MSVC. Default 0/327680 B luma errors, maximum error 0.
Stress 0/6553600 errors. Cold mode failed all five cases even with the event
wait. An early build without the copy barrier showed stale reference data
(including the initial constant 128). Keep synchronization when reusing
surfaces. Other drivers may behave differently.

This tests a GPU copy into initialized decoder surfaces, not arbitrary
texture binding. Input generation uses CPU uploads for reproducibility.
Output readback and blocking waits make this a correctness test only.
Chroma, fractional motion, chained layers, playback and throughput are untested.

## Half-pel 2x benchmark

Build from the repository root in the same x64 developer prompt.

```bat
cl /nologo /std:c++17 /EHsc /W4 /O2 Tests\D3D11H264Reference\upscale.cpp /link d3d11.lib dxguid.lib
upscale.exe
```

The program alternates two synthetic GPU-resident NV12 images. Widths are
multiples of 16. The final visible Y row is replicated to the next multiple
of 16 in height. Each frame copies one input to the initialized L0 reference
and waits for the copy. Three independent non-reference B pictures with
B_L0_16x16 blocks use quarter-sample motion vectors (2,0), (0,2), (2,2).
The source provides the integer samples. Decoder output is copied to three
shader-readable NV12 textures. A compute shader interleaves these four phases
into R8 and bilinearly interpolates the original UV plane into RG8. These
are separate GPU textures, not a packed NV12 output. Both grids use integer
origins. No chroma siting correction or learned detail reconstruction is used.

CPU checks before and after timing cover every visible sample of both inputs,
including boundaries. The reference filter uses [1,-5,20,20,-5,1] with edge
replication. Diagonal filtering keeps full precision until the final shift.
The timed loop does not read back or check each intermediate frame.

After 30 warm-up frames per size, measure 900 individually synchronized frames
with a steady CPU clock, including copies, submission, waits, decode, shuffle
and chroma. FPS is the reciprocal of mean elapsed time. The deadline counter
uses 1000/60 ms. Initialization, input creation, CPU checks, upstream video
decoding, deinterlacing, HDR and presentation are excluded. Results quantify
this standalone path only. See upscale-results.txt for one RTX A4000 run
on Windows driver 32.0.16.2147.

## Compute shader comparison

Build upscale.cpp as above. Run `upscale.exe --compare` (CS first) and
`upscale.exe --reverse` (NVDEC first). With no arguments the original
NVDEC-only test runs without performance counters. The comparison needs
access to Windows GPU Engine performance counters.

The CS path performs the entire luma filter and interleave in one cs_5_0
dispatch. A group of 16x16 threads loads a 21x21 clamped tile and shares
unrounded horizontal sums. Both paths use identical chroma code. The
comparison runs both modes on the same D3D11 device with the same input
textures. The decoder is initialized once per resolution. No decode commands
are submitted during the CS measurements. Both paths wait for GPU completion
per frame. NVDEC includes its extra reference copy, synchronization, decode,
three output copies and final shader. Results measure end-to-end processing
of resident textures, not isolated shader or decoder execution time.

In each order and for each mode, run 30 warm-up frames followed by 900
uncapped frames for wall time. Separately pace to 60 fps with 30 warm-up
frames and 180 measured frames. PDH reports Windows GPU Engine utilization
for this PID during the paced interval, summed by engine type. The 3D queue
includes compute dispatches and can include transfers and waits. It does
not measure SM occupancy. Different engine percentages are not additive.
Pacing can catch up after a late frame. The over16.67 counts are from the
uncapped test. GPU clocks and other workloads were not controlled.

See comparison.txt for both runs. The summary uses equal-weight means
of the two orders. Input sizes in the device banner include padding.
The per-mode timing rows use visible dimensions.

Both orders request a 1 ms timer period throughout the test process.
The two P50 columns show CS-first and NVDEC-first runs respectively.
The threshold count is the sum across runs. Timing uses CPU wall-clock
including scheduling stalls. Treat the results as system-specific.

| Input | Mode | Mean ms | P50 ms (1 / 2) | >16.67 ms /1800 | 3D % | Decode % | Copy % |
|---|---|---:|---:|---:|---:|---:|---:|
| 720x480 | CS | 0.079 | 0.042 / 0.077 | 0 | 0.298 | 0.000 | 0.000 |
| 720x480 | NVDEC | 1.764 | 1.744 / 1.264 | 0 | 1.235 | 11.116 | 0.132 |
| 960x540 | CS | 0.175 | 0.057 / 0.147 | 0 | 0.358 | 0.000 | 0.000 |
| 960x540 | NVDEC | 2.123 | 2.266 / 1.656 | 0 | 1.066 | 12.753 | 0.121 |
| 1280x720 | CS | 0.170 | 0.091 / 0.090 | 0 | 0.721 | 0.000 | 0.000 |
| 1280x720 | NVDEC | 2.431 | 2.294 / 2.157 | 0 | 1.514 | 17.922 | 0.105 |
| 1440x1080 | CS | 0.225 | 0.105 / 0.128 | 0 | 0.773 | 0.000 | 0.000 |
| 1440x1080 | NVDEC | 3.868 | 3.393 / 3.281 | 3 | 1.756 | 26.013 | 0.094 |
| 1920x1080 | CS | 0.195 | 0.140 / 0.198 | 0 | 1.273 | 0.000 | 0.000 |
| 1920x1080 | NVDEC | 4.470 | 4.144 / 4.141 | 0 | 1.807 | 33.590 | 0.095 |
| 2560x1440 | CS | 0.257 | 0.201 / 0.244 | 0 | 1.704 | 0.000 | 0.000 |
| 2560x1440 | NVDEC | 7.266 | 6.886 / 6.917 | 0 | 2.764 | 54.109 | 0.090 |

## Single-dispatch x2 residual CNN

Build upscale.cpp as above with the checked-in Source/CnnModels/weights.h. The benchmark still
creates a D3D11 H.264 decoder for the shared test harness. Neither timed
shader submits any video decode operations. Run `upscale.exe --cnn` for
6-tap then CNN and `upscale.exe --cnn-reverse` for the opposite order.
Timing and PDH sampling are identical to --compare. CS means 6-tap.
Outputs are separate 8-bit luma and interleaved chroma textures.

Each luma invocation subtracts the center sample from a clamped 5x5 patch,
divides by 32, then evaluates Conv5x5(1,16), ReLU, Conv1x1(16,12), ReLU,
Conv1x1(12,4). Multiply the four residuals by 32 and add the original
center before interleaving TL/TR/BL/BR. Inference uses 672 FP32 parameters
and 640 MACs per LR pixel. Chroma is unchanged from the baseline method.
For random input the CNN checker tests all phases on a 31-pixel grid plus
the last row/column with a tolerance of one code value versus scalar FP32.
Its error counts and maximum are for out-of-tolerance samples only.

### Training and evaluation

Use an empty scratch directory with a copy of the executable. Point TEST
at the absolute path to this test directory. The scripts depend on local
Windows ThemeA-D wallpapers under C:/Windows/Web/Wallpaper and Python
with NumPy, Pillow, SciPy and PyTorch. Images are not distributed.

```bat
python "%TEST%\quality.py" prepare
upscale.exe --quality
python "%TEST%\quality.py" score
```

This writes q*.lr and q*.sr in the current directory. The two GPU methods
consume identical inputs. For optional retraining, run train.py on CUDA in
a scratch directory, replace Source/CnnModels/weights.h with the generated header and rebuild.
Adam uses random 5x5 patches from ThemeA-C (img20-31) at native and 60%
scale, Gaussian sigma 0.7/0.85/1.0 then even-coordinate decimation.
Training is stochastic and exact weights may vary by environment.

The four ThemeD evaluation pictures (img32-35) are each center-fitted with
Lanczos to the output dimensions. Very large references may be upsampled.
Blur and subsample as above with sigma 0.85 or 0.5. PSNR uses 255 peak
over the entire 8-bit grayscale plane. SSIM uses an 11x11 Gaussian window,
sigma 1.5, population moments and valid centers. Report arithmetic means
over four images. This measures synthetic degradation on stills, not
broadcast compression, color fidelity or temporal stability.

RTX A4000, equal-weight averages across both test orders. See cnn-results.txt.
A positive PSNR gain on matched blur does not imply a gain on sharper sources.
In these tests sigma 0.5 consistently favored the six-tap baseline.

| Input | Mode | Mean ms | P50 ms (1 / 2) | >16.67 ms /1800 | 3D % | Decode % | Copy % |
|---|---|---:|---:|---:|---:|---:|---:|
| 720x480 | CS | 0.088 | 0.044 / 0.070 | 0 | 0.351 | 0.000 | 0.000 |
| 720x480 | CNN | 0.203 | 0.146 / 0.121 | 0 | 0.879 | 0.000 | 0.000 |
| 960x540 | CS | 0.144 | 0.052 / 0.139 | 0 | 0.480 | 0.000 | 0.000 |
| 960x540 | CNN | 0.269 | 0.237 / 0.155 | 0 | 1.224 | 0.000 | 0.000 |
| 1280x720 | CS | 0.144 | 0.084 / 0.109 | 0 | 0.689 | 0.000 | 0.000 |
| 1280x720 | CNN | 0.310 | 0.268 / 0.240 | 0 | 1.930 | 0.000 | 0.000 |
| 1440x1080 | CS | 0.204 | 0.124 / 0.144 | 0 | 0.931 | 0.000 | 0.000 |
| 1440x1080 | CNN | 0.449 | 0.372 / 0.367 | 0 | 3.277 | 0.000 | 0.000 |
| 1920x1080 | CS | 0.265 | 0.135 / 0.146 | 0 | 1.012 | 0.000 | 0.000 |
| 1920x1080 | CNN | 0.587 | 0.441 / 0.459 | 0 | 4.171 | 0.000 | 0.000 |
| 2560x1440 | CS | 0.311 | 0.191 / 0.190 | 0 | 1.710 | 0.000 | 0.000 |
| 2560x1440 | CNN | 0.894 | 0.766 / 0.753 | 0 | 7.053 | 0.000 | 0.000 |

```text
720x480 sigma=0.85 6tap 43.688 0.99178 CNN 46.711 0.99362 PSNRwins=4/4
720x480 sigma=0.5 6tap 45.116 0.99254 CNN 42.825 0.98968 PSNRwins=0/4
960x540 sigma=0.85 6tap 45.334 0.99291 CNN 47.988 0.99404 PSNRwins=4/4
960x540 sigma=0.5 6tap 46.600 0.99325 CNN 44.300 0.99059 PSNRwins=0/4
1280x720 sigma=0.85 6tap 47.110 0.99373 CNN 49.307 0.99432 PSNRwins=3/4
1280x720 sigma=0.5 6tap 48.166 0.99374 CNN 45.902 0.99127 PSNRwins=0/4
1440x1080 sigma=0.85 6tap 48.610 0.99454 CNN 50.351 0.99465 PSNRwins=3/4
1440x1080 sigma=0.5 6tap 49.720 0.99462 CNN 47.183 0.99217 PSNRwins=0/4
1920x1080 sigma=0.85 6tap 50.009 0.99556 CNN 51.460 0.99541 PSNRwins=3/4
1920x1080 sigma=0.5 6tap 51.118 0.99567 CNN 48.501 0.99356 PSNRwins=0/4
2560x1440 sigma=0.85 6tap 52.506 0.99679 CNN 53.081 0.99644 PSNRwins=2/4
2560x1440 sigma=0.5 6tap 54.120 0.99716 CNN 50.582 0.99548 PSNRwins=0/4
```

## Broadcast x2 vs Lite

Build upscale.cpp as above. Run `upscale.exe --broadcast` and
`upscale.exe --broadcast-reverse`. CNN in the log is the original Lite
model. Broadcast uses a 7x7 patch, 32 and 24 hidden ReLU channels and
four subpixel residuals (2492 FP32 parameters, 2432 MACs per input
pixel). The shader and the scalar reference share the Lite evaluation
layout with different dimensions. Both models are single-frame luma
models. UV remains bilinear. No CUDA or Python is needed for playback
of the benchmark. Existing timing, PDH and CPU spot-check conventions
apply. No renderer changes are included.

### Building a local dataset

Use completed MPEG-2 video transport streams on disk. In an empty scratch
directory with upscale.exe, set TEST to the test directory. The Python
scripts use PyAV 19, NumPy, Pillow, SciPy and CUDA PyTorch. Only run the
training step to replace the bundled model. It writes broadcast.h in the
current directory. Copy it to Source/CnnModels and rebuild before testing new weights.

```bat
python "%TEST%\broadcast.py" a.ts b.ts c.ts d.ts e.ts f.ts
python "%TEST%\broadcast_quality.py" prepare g.ts h.ts i.ts j.ts
upscale.exe --broadcast-quality
python "%TEST%\broadcast_quality.py" score
```

Use four different 1440x1080 programs for evaluation. The test uses the
stored pixel grid without display aspect correction. Scratch files b*.lr,
b*.ref and b*.sr contain local luma samples. Do not publish recordings.
Different recordings and training environments will give different results.

Training takes five short clips from each of six recordings. FFmpeg bwdif
produces one progressive picture per decoded frame. Pick a detailed 896x512
crop in each clip. Apply Gaussian blur (sigma 0.5/0.7/0.9/1.15), 2x
decimation and optional unsharp masking or softening. Encode and decode
each seven-frame sequence with MPEG-2, two B frames, fixed qmin=qmax
chosen among 3, 5, 8, 13 and 20. The training set uses display positions
0, 2, 3 and 5 (I, B, P, B). Blocks and ringing arise from actual encoding,
not artificial overlays. The MSE training objective does not label individual
noise types. Adam runs for 8000 steps on 8192 randomly drawn patches per
step. The target is the source before the extra degradation and already
contains broadcast artifacts.

### Interpretation

Four held-out clips use one reference each at display positions 0/2/3/5.
Resize each to the target using Lanczos before generating lower-resolution
inputs. Higher resolutions therefore include interpolated reference detail.
Clean, light and heavy share sigma 0.85 with no extra codec, Q4 and Q15
respectively. Sharp uses sigma 0.5, unsharp gain 0.35 and Q8. Each score
is an unweighted four-program average from GPU readback. The columns
after each model name are PSNR (dB, peak 255), SSIM (valid 11x11 Gaussian),
MAE on the 8x8 LR grid (every 16th output row or column), and MAE near
edges (3x3 reference range under 8 and 13x13 range above 40). These last
two errors are proxies, not isolated measures of block or mosquito noise.
Wins counts programs with a higher Broadcast PSNR.

The native comparison processes all seven frames in each of the four clips
after deinterlacing without another encode or resize. Grid excess measures
mean adjacent luma change across 8-pixel boundaries minus the mean at
interior offsets 3 and 4 on the original sample grid in both directions.
Xgradient is mean absolute horizontal difference at full output resolution.
Neither metric proves higher fidelity without an uncompressed source.

Measured on RTX A4000. The timing and utilization columns average both
orders. See broadcast-results.txt for per-run logs and quality scores.

| Input | Mode | Mean ms | P50 ms (1 / 2) | >16.67 ms /1800 | 3D % | Decode % | Copy % |
|---|---|---:|---:|---:|---:|---:|---:|
| 720x480 | CNN | 0.255 | 0.246 / 0.139 | 0 | 0.933 | 0.000 | 0.000 |
| 720x480 | Broadcast | 0.825 | 0.666 / 0.667 | 0 | 4.568 | 0.000 | 0.000 |
| 960x540 | CNN | 0.267 | 0.199 / 0.208 | 0 | 1.054 | 0.000 | 0.000 |
| 960x540 | Broadcast | 1.069 | 0.955 / 0.959 | 0 | 7.431 | 0.000 | 0.000 |
| 1280x720 | CNN | 0.384 | 0.246 / 0.237 | 0 | 2.061 | 0.000 | 0.000 |
| 1280x720 | Broadcast | 1.852 | 1.647 / 1.686 | 0 | 12.851 | 0.000 | 0.000 |
| 1440x1080 | CNN | 0.495 | 0.379 / 0.369 | 0 | 3.179 | 0.000 | 0.000 |
| 1440x1080 | Broadcast | 3.083 | 2.850 / 2.875 | 0 | 20.840 | 0.000 | 0.000 |
| 1920x1080 | CNN | 0.586 | 0.467 / 0.483 | 0 | 4.277 | 0.000 | 0.000 |
| 1920x1080 | Broadcast | 4.119 | 3.882 / 3.912 | 0 | 25.056 | 0.000 | 0.000 |
| 2560x1440 | CNN | 0.881 | 0.773 / 0.795 | 0 | 7.155 | 0.000 | 0.000 |
| 2560x1440 | Broadcast | 7.326 | 7.185 / 7.269 | 0 | 39.775 | 0.000 | 0.000 |

Under heavy recompression, Broadcast improved PSNR in 24/24 comparisons.
Without additional compression, mean PSNR was lower at all sizes. Native
grid excess fell from 0.585 to 0.081 while Xgradient fell from 2.706 to
2.145, indicating a smoothing tradeoff.

## Locally adaptive x2 CNN

Build upscale.cpp as above. Run `upscale.exe --adaptive` and
`upscale.exe --adaptive-reverse` for Lite (CNN), Broadcast and Adaptive
in opposite orders. All models use one dispatch and the same RGB-independent
luma and UV layout. Compiled bytecode is reused across resolutions. The
per-frame and paced measurement procedures are the same as above.

Adaptive starts with the original frozen Lite prediction before clamping.
A second branch learns a signed correction and a scalar gain per LR pixel.
Both branches use the same centered, normalized 5x5 luma patch. The four
additional inputs are mean absolute mixed differences (a high-frequency
noise proxy), magnitude of the coherent gradient (L1), mean absolute
second differences summed over both axes, and proximity to the 8x8 grid
(x or y modulo 8 equals 0 or 7). Texture can also produce high-frequency
responses. The grid assumes that coordinate zero is block aligned.

The correction is a 29 -> 20 -> 16 -> 4 ReLU network with linear output.
The gain is a sigmoid of an affine function of the four additional inputs.
Both see edge strength. The direct edge coefficient in the trained sigmoid
is small. Do not interpret the gain alone as a noise probability.
The output adds gain times correction to the Lite residual before scaling,
adding center luma and clipping. 672 frozen plus 1009 trainable parameters
give 1681 total, excluding 3 padding floats. No inter-frame state is used.

Train with the same six recordings as Broadcast using
`python "%TEST%\adaptive.py" a.ts b.ts c.ts d.ts e.ts f.ts`. This writes
adaptive.h in the working directory. Copy the new header into Source/CnnModels before rebuilding.
For each training clip add four examples with sigma 0.85 and no extra
compression to the previous 16 compressed examples (600 images total).
Use 9000 Adam steps with a smoothed absolute plus squared error loss.

Use the existing four-program evaluation files generated by the Broadcast
prepare command. Then run:

```bat
upscale.exe --adaptive-quality
python "%TEST%\broadcast_quality.py" adaptive
```

Files b*.adaptive contain interleaved triples of full Y planes in Lite,
Broadcast, Adaptive order. See adaptive-results.txt for the per-run timing
logs and quality results. The same tolerances and quality metrics as
Broadcast apply. The logged native values are in model order.
The optional check_adaptive.py script compares the first two planes
against b*.sr from --broadcast-quality. It also measures absolute output
change vs Lite at the integer phase every five pixels on native frames.
Flat is mixed response <2 and gradient <2, busy is mixed response >=5 and
gradient <2, edge is gradient >=10, in 8-bit luma units. These are
diagnostics of correction magnitude, not quality scores.

RTX A4000. Means of two orders. Timing is in ms. 3D utilization is in
percent of the Windows engine at 60 fps for the benchmark PID.

| Input | Lite ms | Broadcast ms | Adaptive ms | Lite 3D | Broadcast 3D | Adaptive 3D |
|---|---:|---:|---:|---:|---:|---:|
| 720x480 | 0.237 | 0.819 | 0.436 | 0.925 | 5.745 | 2.356 |
| 960x540 | 0.189 | 1.170 | 0.536 | 0.843 | 7.893 | 4.019 |
| 1280x720 | 0.325 | 1.893 | 0.895 | 1.825 | 13.668 | 6.994 |
| 1440x1080 | 0.401 | 3.152 | 1.542 | 2.782 | 21.282 | 10.851 |
| 1920x1080 | 0.527 | 4.373 | 2.098 | 4.106 | 25.667 | 14.609 |
| 2560x1440 | 0.957 | 7.989 | 4.082 | 6.515 | 44.140 | 28.449 |
