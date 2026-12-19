# D3D11 two-way frame interpolation probe

memc.cpp is a standalone experiment. The renderer contains an RGB version of its
adaptive mode, see [Renderer](#renderer). The experiment requires feature level 11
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


## NVIDIA Optical Flow comparison

The original CS experiment above remains the default. Build one variant per
scratch directory. Use the same .pair, .ref and clips.json files for all.
For NVOF use the Optical Flow SDK 5.0 interface headers nvOpticalFlowCommon.h
and nvOpticalFlowD3D11.h on the include path. The tested MIT headers are
[here](https://github.com/jp7677/dxvk-nvapi/tree/1e0dc821639b505bd0a950e37074eb3a5d32efd0/inc/nvofapi).
See the [NVIDIA guide](https://docs.nvidia.com/video-technologies/optical-flow-sdk/nvofa-programming-guide/index.html).
Use a supported NVIDIA GPU as the default D3D11 adapter. There is no fallback
on init, registration or execution failure.

```bat
rem Medium
cl /nologo /std:c++20 /MT /EHsc /O2 /W4 /D_CRT_SECURE_NO_WARNINGS /DUSE_NVOF memc.cpp
rem Fast
cl /nologo /std:c++20 /MT /EHsc /O2 /W4 /D_CRT_SECURE_NO_WARNINGS /DUSE_NVOF /DOFA_FAST memc.cpp
```

For optional secondary device-wide counters add /DMEASURE_OFA and put the CUDA
Toolkit include and lib/x64 directories on INCLUDE and LIB respectively.
This uses NVML device 0, which must match the selected adapter for comparison.
Without NVML ofa_device is -1. The main comparison uses process-specific
Windows GPU Engine counters. A missing WDDM engine also reads as zero.

Both variants copy luma into shared NV12 textures with neutral chroma.
Private textures failed the 8-pixel synthetic motion test on this driver.
One bidirectional NVOF call per pair writes two signed S10.5 fields on a
4x4 grid. Temporal hints are disabled because the input pairs need not
be consecutive. Compute averages four vectors per direction to match the
original 8x8 grid, replicating the edge on partial blocks. The cut detector,
midpoint refinement, warp, chroma and blending are shared. The comparison
includes packing and conversion. The probe still needs the next input frame.

### results/optical-flow

Each backend was timed in a separate run at stock dynamic clocks, with the
same 18 resident pairs per resolution. Each of three trials lasts about
three seconds. Sample size is small and the driver can change clocks.
The table uses elapsed wall time from dispatch submission through completion
of a D3D11 event per midpoint at 29.97 Hz. The timestamp batch columns are
supplementary because multiple engines may overlap. Median and p95 in
overview.csv are medians of the three per-trial statistics. The engine
percentages are separate, never additive. A miss is a missed 33.37 ms
processing deadline, not a measured player drop.

- timings.csv contains all paced trials. For Medium all active counters
  outside 3D, decode and copy were confirmed as engtype_OFA_0 in the log
  and separated into ofa_process. Fast uses the explicit OFA counter.
- overview.csv uses step 1. wins_vs_cs counts strictly lower frame MSE.
- quality.csv and frames.csv contain the two spacings and the per-pair
  metrics. The memc label in score.py is renamed CS, Fast or Medium.
- continuous.csv contains 90 reconstructed frames per recording per method
  aggregated at 1440x1080. The held and blended controls use the same frames.
  These areas overlap the pair tests. All 4K data comes from scaled HD.

## Adaptive motion compensation

Build in a separate scratch folder with the CS command above and add
/DADAPTIVE for the standard profile or /DADAPTIVE_STRONG for stronger
suppression. Neither profile requires NVOF or CUDA. Run the same prepare,
benchmark, scoring and stream commands. Run python adaptivecheck.py with
each adaptive executable named memc.exe for the mixed-motion test.

Both profiles reuse the bidirectional compute search. The midpoint pass
samples the forward and reverse fields at the endpoints implied by the
winning displacement. It estimates reliability from vector disagreement,
the absolute matching residual and its improvement over zero motion.
The zero-motion candidate is lane 15, which is never overwritten by the
tree reduction. The two cost penalties are removed before comparing errors.
The midpoint texture stores displacement, confidence and displacement
length. Interpolated length minus length of the interpolated vector detects
cancellation at motion boundaries. Pixel-level agreement modulates trust
for both luma and chroma. Low trust favors the arithmetic mean, except for
cuts, which still hold the earlier frame. Standard preserves high-contrast
motion when the warped samples agree. Strong favors averaging. There is
no cadence detector or access to withheld reference frames on the GPU.

### results/adaptive

Adaptive = standard, Conservative = strong. Both were timed on the same
RTX A4000 driver 621.47 with the same 36 pairs per size and four consecutive
segments as the Optical Flow test. CS, Fast and Medium timing and continuous
results are from the preceding comparison. The same measurement protocol
applies. batch_ms uses the D3D11 timestamp median. wall_ms includes event
completion in paced trials. Dynamic clocks and scheduling make small timing
differences unreliable. Per-trial values are in timings.csv. Overview uses
step 1. Quality includes steps 1 and 2 as well as step 0 (combined).
The thresholds were adjusted on these recordings, including the four short
segments. Treat the results as development measurements. New recordings
are needed to estimate generalization. No display, decoding or audio was
timed. No renderer settings were changed.


## Temporal adaptive interpolation

Build with /DADAPTIVE as above. The original adaptive mode remains available
without runtime flags. For ordered input, use:

```bat
memc.exe --temporal 30 --stream 1440 1080
python cadencecheck.py
```

Choose 24, 30 or 60 to describe the *input clock* (including 1000/1001
variants). The raw file has no timestamps. The estimated underlying cadence
is separate. cadence.bin contains one little-endian float4 per interval:
estimated rate (0 if unknown), stepped flag, weak-change flag, history count.
Only interpret weak change if count is positive. Cuts clear the count.
Recreate or reset the interpolator for seeks or source discontinuities.

The shader compares ten successive coarse luma changes against a relative
threshold. It checks for 2:2 and 3:2 repetition, the 4-in-5 pattern at
30 Hz, full-rate changes and sparse exposure changes. Classification is
global, so tickers, camera motion, static pictures, noisy fields and mixed
cadences can obscure the pattern. This is not inverse telecine. Static or
ambiguous windows can be unknown. Even a full-rate classification does
not establish the original production rate.

The motion pass traces each block back along its displacement to sample
the preceding stabilized field. It blends up to 38% history when vectors
agree, using both confidences. It rejects cuts, repeated exposures, steps,
opposing motion and invalid lookups. The synthesis pass preserves stepped
exposures on transitions and favors averaging weak changes. Telecine-like
windows attenuate unreliable motion compensation. The output still doubles
the input clock. Only GPU textures carry state between pictures. Diagnostic
readback happens outside the timed intervals.

### Reproducing results/temporal

Use an empty scratch directory with about 30 GB free. The input files and
all intermediate images stay local. Use the same recording order as above.

```bat
cl /nologo /std:c++20 /MT /EHsc /O2 /W4 /D_CRT_SECURE_NO_WARNINGS /DADAPTIVE memc.cpp
cl /nologo /std:c++20 /EHsc /O2 /W4 sequence_score.cpp
python sequence.py news.ts music.ts animation1.ts information.ts animation2.ts racing.ts
memc.exe --sequence
memc.exe --temporal 30 --sequence
memc.exe --temporal 60 --sequence
sequence_score.exe
python sequence_summary.py
```

The first two runs skip odd 59.94p pictures before GPU upload, with a reset
between clips. The 60 Hz pass reports cadence on all deinterlaced pictures
in long.seq separately. It does not supply hints to the 30 Hz comparison.
All clips begin near byte fraction 0.46. Each resolution uses 30 consecutive
withheld references per recording (180 total). The 1440x1080 long rows
use 90 per recording, including the first 30. No frame selection by quality.

The timing pass uses preloaded inputs, 24 warmups and three successive
trials of two recordings each, 60 insertions per trial at 30000/1001 Hz.
Each timing includes submission and GPU completion. Report medians of trial
medians, P95s and process 3D utilization. Different scenes and dynamic GPU
clocks confound small differences. Misses count 33.37 ms deadlines. The
default benchmark is unchanged. No decode, upload, diagnostic readback,
presentation, CNN or audio is included in the timed pass.

PSNR uses pooled luma MSE. SSIM uses non-overlapping 8x8 blocks. delta_mae
is the mean absolute change of signed luma reconstruction error between
successive inserted pictures within a clip. It is a proxy for error stability,
not a measurement of perceived judder. Cadence counts are estimates, with
unknown including warmup, cuts and insufficient evidence. Repeat and cut
are separate diagnostic flags, not additional classes.


## Regional cadence and interpolation

Build with /DADAPTIVE as for the temporal test. Select --regional in place
of --temporal, for example memc.exe --regional 30 --stream 1440 1080.
Run python regioncheck.py for simultaneous 60/30/24/12 Hz and static
content at 60 Hz, and 30/24/10 Hz and static content at 30 Hz. These are
controlled tests of cadence and synthesis, including a partial tile row.

A compute group averages absolute luma change over a 16x16 area of the
quarter-size pyramid. Each 64x64 region has ten intervals of history and
an independent cadence decision. Cuts reset the entire grid. A periodic
isolated update every two to five intervals can trigger exposure hold.
A quiet window takes precedence. Repeated or nearly static tiles favor
averaging, stepped transitions favor the first picture and lower detected
rates temper motion compensation. Other moving or unclassified regions
use adaptive motion compensation. Vector history uses the local decision.
The synthesis pass bilinearly samples continuous policy weights around
region centers, never interpolating class IDs. Tiles are screen-fixed,
so multiple layers within one tile or crossing its edge remain ambiguous.
No inverse telecine or change to presentation times is performed.

The stream trace regions.bin stores one float4 grid per input interval,
row-major, height ceil(H/64), width 1+ceil(W/64). Column zero contains the
global history (only the first row is meaningful for classification).
Columns 1 onward store local rate (-1 quiet, 0 unknown or stepped),
stepped, weak change and history length. Regional sequence traces concatenate
grids for the seven sizes and long clip, or just the long clip at 60 Hz.

### results/regional

Use the temporal preparation and build commands, then run in order:

```bat
memc.exe --temporal 30 --sequence
memc.exe --regional 30 --sequence
memc.exe --regional 60 --sequence
sequence_score.exe --regional
python region_summary.py
```

Timing and image metrics follow the temporal protocol above. The baseline
was remeasured on the same six inputs. The long-clip assessment overlaps
the short clips. psnr_without_rally recomputes pooled PSNR without the
sixth recording as a sensitivity check. Both sets are development data.
The 60 Hz pass is diagnostic only. regional-cadence.csv gives grid-time
fractions for 1440x1080 including warmup and partial edge tiles. Mixed
counts intervals with at least two motion classes (24, 30, 60, stepped)
each covering at least 5% of tiles. Neither class shares nor mixed counts
measure accuracy against a production frame-rate label.


## Motion-tracked history

Use the adaptive build from the temporal test. Select --tracked 30 --stream
1440 1080 for the tracked path. Run python trackcheck.py to check translation
across tile boundaries, periodic holds, occlusion and reset. The original
--regional and --temporal modes remain available.

Each 8x8 block in the second image pulls history from the previous image
using backward flow. A forward/reverse check, endpoint bounds and a luma
residual gate reject unreliable matches. Two alternating half-float textures
each have three stacked planes. They store the backward vector, age and
10-bit change mask, sub-block remainder and smoothed velocity, then policy
weights. The mask stores observed local changes along the estimated path,
not duplicated frames from the future. Fractional travel is accumulated
before selecting a predecessor. This is block tracking, without segmentation
or persistent object IDs. Competing motions, textureless areas and occlusions
can break a trajectory. The fixed-region policy remains the fallback.

The midpoint reads the velocity at its estimated endpoint and only blends
similar vectors. Synthesis uses interpolated tracked weights for sparse holds,
periodic motion or weak samples in addition to the regional weights. These
weights can increase suppression but cannot override a regional hold.
A scene cut or an explicit reset invalidates the tracks. The full-resolution
output still alternates originals and inserted midpoints.

### results/tracked

Use sequence.py and both C++ builds described under temporal interpolation.
Run the following in an empty scratch folder with the six recordings in
the same order and about 30 GB of free space.

```bat
memc.exe --regional 30 --sequence
memc.exe --tracked 30 --sequence
memc.exe --tracked 60 --sequence
memc.exe --tracked 30 --paired
sequence_score.exe --tracked
python track_summary.py
```

For streaming, tracks.bin stores one row-major half4 per 8x8 block per
interval (round dimensions up). Its components are backward dx, dy, age
and update mask. The sequence traces tracked.bin and tracked-native.bin
concatenate the same layout in the temporal test order. Retention counts
moving blocks with nonzero vectors, excluding cuts. Age 1 is a restart,
ages 2 to 10 are retained, age 10 fills the window. A long track is not
proof of a correct match. Native 59.94p diagnostics are independent of
the 29.97 to 59.94 interpolation and quality runs.

Use ms, p95 and gpu3d for the paced comparison. The separate --paired
pass eliminates per-frame CPU waits and uses disjoint-checked D3D11
timestamps on resident clips. Each 30-interval clip is warmed up in both
modes and timed in both orders. gpu_ms is the median of 12 batch means.
gpu_ratio is the median of the 12 tracked/fixed ratios, not the ratio
of the medians. The two timing protocols are not interchangeable.

## Renderer

`Source/FrameInterpolator.*` is the /DADAPTIVE algorithm without any history
and with a check for failed matches, see below. It is applied to the converted
RGB picture before scaling and subtitles. It is off
by default. Switch on "Frame interpolation" in the settings, stored
as the DWORD `FrameInterpolation` under
`HKCU\Software\MPC-BE Filters\MPC Video Renderer`.

Progressive sources, and film in interlaced video as described below, are shown
on D3D11 with one picture per refresh if the display refreshes at least 1.1
times as often. The rate is a simple
fraction of the source rate, chosen by CInterpolationSchedule:

| Source | Display | Pictures per source picture | Positions between two source pictures |
|---|---|---|---|
| 23.976 | 60 | 5/2 | 0.4 0.8, then 0.2 0.6 and the source picture |
| 25 | 60 | 12/5 | multiples of 1/12 |
| 29.97 | 60 | 2 | 0.5 |
| 50 | 60 | 6/5 | multiples of 1/6 |
| 23.976 | 120 | 5/2 | every other refresh |
| 23.976 | 144 | 3 | every other refresh |

Faster displays show each picture for several refreshes, with at least about
60 pictures per second and twice the source rate. The fraction may be 0.15 %
off, the factor between 60 and 59.94 Hz leads to one irregular refresh in
about 17 seconds.

Other sources are shown as before, with the reason in the statistics.
Pictures after a seek or a gap and pictures shown while paused or stepping
are source pictures. If the playback pauses at a generated picture, or if
the next sample is more than 0.1 seconds away, the source picture replaces
it.

Interpolation needs the picture in its original size, so shaders do the scaling
then. D3D11 video processor scaling, including Super Resolution, is used while
nothing can be interpolated, e.g. with 60 different fields per second. The renderer switches
after 3 samples at the start and after 48 samples in a row later, so that a
short change does not switch the scaling back and forth.

All pictures are shown at the time of their position, so the source pictures
among them keep their presentation time. Samples are requested early enough
to draw the pictures in front of them, only the decision to drop a sample
still depends on its own time. Only the source picture is shown if the
others cannot be drawn in time, or if the sample comes too late for them.
That is always the case for live sources that deliver samples just in time.

The motion is searched once for each pair of source pictures, only the steps
after it depend on the position.

Build the x64 Release renderer first, it creates the memc_*.h files. Then, in
a scratch directory with memc.exe built with /DADAPTIVE:

```bat
set REPO=C:\path\to\VideoRenderer
set TEST=%REPO%\Tests\D3D11FrameInterpolation
set CL=/nologo /std:c++20 /MT /EHsc /O2 /DUNICODE /D_UNICODE /DNDEBUG /D_CRT_SECURE_NO_WARNINGS /I%REPO%\Include
cl /DNOMINMAX /I%REPO%\_obj\Release_x64\MpcVideoRenderer %TEST%\component.cpp %REPO%\Source\DX11Helper.cpp
python %TEST%\componentcheck.py component.exe memc.exe recording.ts 0.46
component.exe 1920 1080 in.bgra
cl /DNOMINMAX /I%REPO%\_obj\Release_x64\MpcVideoRenderer %TEST%\matcher.cpp %REPO%\Source\DX11Helper.cpp %REPO%\Source\Times.cpp
python %TEST%\matchercheck.py matcher.exe
cl /I%REPO%\Source %TEST%\playback.cpp /link /MANIFEST:EMBED /MANIFESTINPUT:%TEST%\playback.manifest
python %TEST%\playbackcheck.py playback.exe %REPO%\_bin\Filter_x64\MpcVideoRenderer64.ax LAV-x64-folder
python %TEST%\modes.py memc.exe recording.ts 0.46 name
python %TEST%\artifacts.py old-component.exe component.exe sheet.png movie.mp4 recording.ts
```

componentcheck.py compares both implementations with withheld pictures and
checks the positions 1/3 and 2/3 of the component. component.exe also tests
the schedule. Without an output file it prints GPU times, and after `pq` it reads
R10G10B10A2 pictures with PQ transfer function. `light` before that selects the search for
slow GPUs, see below. matchercheck.py checks which
fields are put together, the time of each picture, and the combing numbers
against a NumPy version, for all positions of the patterns, video with 60
fields, and edits. playbackcheck.py
plays through LAV Filters with a redirected registry. It reads the position
of a moving bar from every presented back buffer and checks order, rate,
delay, pause, seek, stepping, snapshots, overload, slow decoding, film in
interlaced video and the settings page. It needs a 60 Hz display, HDR switched on in Windows, an adapter
with RTX Video HDR and Super Resolution, and an otherwise idle computer. Use
`../D3D11H264Reference/Playback/regression.py` to compare the output with
the setting off against an older build.

### Output rate

Measured by playbackcheck.py at 59.997 Hz, without drops or skipped pictures
for the two rows with interpolation:

| Source | Pictures per second | Shown for 1 refresh | 2 | 3 |
|---|---|---|---|---|
| 23.976p, setting off | 23.97 | 0 % | 50.6 % | 49.4 % |
| 23.976p, setting on | 59.94 | 99.9 % | 0.1 % | 0 % |
| 29.97p, setting on | 59.94 | 99.9 % | 0.1 % | 0 % |

Doubling 23.976p to 47.95 gave every fourth picture two refreshes.

Before the search range was extended, eight 1080i recordings of live action at 1/3 and 2/3 of 50 ms, mean RGB PSNR:
blend of both pictures 31.23 dB, component 32.76 dB, the component's picture
for the other third 29.15 dB. At 1/2 of 33 ms it is 33.22 dB instead of
32.38 dB for the average. One of the titles is worse than the blend at 1/3
and 2/3, three are worse than the average at 1/2.

The "torn" measure of artifacts.py, see below, on 22 titles, before the search
range was extended:

| Titles | 0.2 | 0.4 | 0.5 | 0.6 | 0.8 |
|---|---|---|---|---|---|
| 14 animation | 5.68 | 7.10 | 8.99 | 7.20 | 5.59 |
| 8 live action | 5.89 | 6.88 | 9.46 | 6.83 | 5.80 |

The single pictures are less torn than midpoints, but 23.976p at 60 Hz now
consists of 80 % generated pictures instead of the 50 % when doubling it.

GPU time in ms on an RTX A4000, each further position costs less because the
search is not repeated:

| Size | First position with the preparation | Second position |
|---|---|---|
| 1440x1080 | 0.33 | 0.11 |
| 1920x1080 | 0.42 | 0.14 |
| 3840x2160 | 1.67 | 0.57 |

Until the groups of the search had 64 lanes, see below, it was 0.47, 0.58 and 2.34 ms for
the first position.

### Modes of the experiment

modes.py on twelve 1080i recordings that were not used to tune these modes, 90 midpoints each, 29.97 to 59.94. Luma
PSNR in dB without cuts. "Moving" counts pictures with a visible change,
"stepped" those where the withheld picture repeats a neighbor, as in
animation and telecined film.

| Recording | Moving | Stepped | Hold | Average | Adaptive | Temporal | Regional | Tracked |
|---|---|---|---|---|---|---|---|---|
| live1 | 90 | 0 | 33.15 | 36.69 | 41.24 | 41.24 | 41.24 | 41.24 |
| live2 | 90 | 0 | 29.89 | 33.42 | 37.38 | 37.36 | 37.38 | 37.38 |
| live3 | 90 | 34 | 31.49 | 34.39 | 33.42 | 33.42 | 33.45 | 33.45 |
| live4 | 0 | 0 | 46.59 | 50.87 | 50.75 | 50.53 | 51.01 | 51.02 |
| live5 | 0 | 0 | 60.07 | 49.44 | 54.60 | 51.06 | 54.43 | 54.24 |
| peer | 60 | 2 | 37.92 | 40.46 | 39.04 | 39.05 | 39.10 | 39.11 |
| film1 | 78 | 68 | 28.25 | 28.77 | 26.67 | 26.93 | 26.40 | 26.42 |
| anime1 | 52 | 49 | 39.89 | 38.39 | 36.39 | 36.40 | 36.52 | 36.53 |
| anime2 | 32 | 27 | 34.54 | 33.20 | 31.34 | 32.01 | 31.33 | 31.33 |
| anime3 | 50 | 50 | 29.22 | 31.93 | 29.38 | 29.28 | 29.63 | 29.67 |
| anime4 | 44 | 43 | 33.85 | 31.93 | 29.74 | 29.92 | 30.07 | 30.09 |
| anime5 | 4 | 0 | 44.51 | 46.31 | 44.81 | 44.79 | 44.45 | 44.43 |

Adaptive is clearly better than averaging with smooth camera or object motion
(live1, live2). It is worse with animation. The pictures from modes.py show
torn contours where no correct match exists: drawn motion larger than the
search range, mouths that open or close, and captions that appear or vanish.
The history of the other modes does not prevent this.

### Failed matches

The renderer therefore compares both pictures again after the motion search
("compare" and "doubt" in FrameInterpolator.hlsl). If they still differ within
5x5 blocks of 8x8 pixels, and the motion did not remove most of the original
difference, this area becomes a blend of both pictures instead of a warp.

The thresholds were chosen with the twelve recordings above and ten
progressive files. artifacts.py compared the component without and with the
check on 22 other titles, before the search range was extended, 24 random moving places each. Mean values, dB better
than the average of both pictures:

| Titles | Between, without | with | Repeated, without | with | Torn, without | with | Withheld picture |
|---|---|---|---|---|---|---|---|
| 14 animation | 2.03 | 2.05 | -2.03 | -1.36 | 14.94 | 8.92 | 5.97 |
| 8 live action | 2.92 | 2.81 | -0.84 | -0.66 | 13.39 | 9.46 | 18.80 |

"Between" are places where the withheld picture shows real motion, "repeated"
those where it repeats a neighbor. "Torn" measures shapes that neither picture
contains. It is not zero for withheld pictures, because e.g. the edges of
moving objects count, too. The failed areas now show a double image. Holding
the earlier picture if most of the change is doubtful was worse in both dB
values. The check adds about 0.02 ms to 0.52 ms at 1920x1080 on an RTX A4000.

### Search range

The first search tests all vectors up to 12 pixels at 1/8 of the size
("searchFirst"), instead of every second one up to 4 pixels.
With the refinements the range is about 110 instead of 46 pixels. The limits
of "doubt" are lowered to 40 % for vectors from 24 to 46 pixels on.

Both were chosen with the 22 titles used for the thresholds above, and with
other places of them that contain large coherent motion. Ranges of 16 and 20
tore more contours there without a clear gain, and projecting the vectors of
both pictures to the missing one as additional candidates had no benefit.
artifacts.py with the previous and the new range on the 22 titles that were
not used for this, 24 places each:

| Titles | Between, before | after | Repeated, before | after | Torn, before | after |
|---|---|---|---|---|---|---|
| 14 animation | 2.07 | 2.70 | -1.34 | -1.43 | 8.99 | 8.69 |
| 8 live action | 2.81 | 2.83 | -0.66 | -0.91 | 9.46 | 9.48 |

One animation title contributes most of the gain, 0.96 to 6.89 dB. The mean
of the other 13 is 0.2 dB. At places with large motion in nine of the 22
titles, the gain over the average rises from 0.35 to 0.70 dB, SSIM over the average
from 0.051 to 0.073, and torn from 18.4 to 19.6. Drawn motion without an exact
match still fails. On 1920x1080 the search takes about 0.03 ms longer.

### Slow GPUs

A thread group of the search had 32 lanes for one block, and one of "motion" 16. The
integrated GPU of a Ryzen 7 5825U runs 64 lanes at once, so half or three quarters of them
were idle. Now each group handles several blocks, and all candidates of a block share the
samples that they are compared with. The pictures are identical, also with odd sizes and
PQ. GPU time there in ms for each 1440x1080 source picture with 2.5 pictures, under load:

| | Search | Motion | Everything else of the interpolation | All |
|---|---|---|---|---|
| Before | 3.9 | 3.3 | 2.3 | 9.5 |
| 64 lanes | 1.5 | 1.0 | 2.4 | 4.9 |
| 64 lanes, lighter search | 0.6 | 1.0 | 2.4 | 4.0 |

The lighter search ends one level earlier, at half the size. "motion" refines its vectors
by one pixel anyway. CSearchEffort selects it only if pictures get lost and the GPU is the
reason: at least 2 of 96 source pictures without generated ones, and more than a third of
the time between two pictures for the search and the first picture. A fast GPU that is
disturbed keeps the full search. It returns when the time is below a sixth. The
statistics show "light search" meanwhile.

artifacts.py with the full and the lighter search on the 22 titles that were not used for
any choice, 24 places each:

| Titles | Between, full | lighter | Repeated, full | lighter | Torn, full | lighter |
|---|---|---|---|---|---|---|
| 14 animation | 2.70 | 2.63 | -1.43 | -1.38 | 8.69 | 8.56 |
| 8 live action | 2.41 | 2.36 | -1.29 | -1.27 | 6.55 | 6.27 |

Comparing only every second pixel in "motion" as well took 0.4 ms less and lost a little
more on the titles used for tuning (3.17 dB instead of 3.19 dB, full search 3.28 dB), so it
is not used.

The GPU time at the pace of playback says little, because the clock follows the load. The
same scaling took 2 ms in some runs and up to 12 ms in others, and the GPU was busy for 83 %
of the time in one run and 35 to 39 % in four others with the same program. In the slow
state the picture with the longest delay was finished 55 ms after its turn in 95 % of the
cases before, 43 ms with 64 lanes and 41 ms with the lighter search (one run each, whole
pictures, scaled to 2880x2160), and 58, 37 and 32 ms in a small window. In the fast state
it was about 26 ms before and 22 to 23 ms in most runs after. This was measured without a
window and without decoding.

Playback of the same film recording on that computer, 30 s per run, skipped pictures of
about 1490 in the order before, after, after, before:

| Window | Before | After | After | Before |
|---|---|---|---|---|
| 3840x2160 | 12 | 0 | 14 | 2 |
| 960x540 | 16 | 2 | 2 | 24 |

In the small window both runs after are better than both before. At 3840x2160 there is no
difference. The statistics at the end of the runs did not show the lighter search. But the
version before skipped 58 and 228 pictures in the same test some hours earlier, see "Film
in interlaced video" below, so the computer was probably in the fast state this time. The
slow state has not been compared in playback.

### HDR

HDR10 and the output of RTX Video HDR are PQ codes at this point. Equal steps
of PQ are not equally visible to the search and its thresholds, which were
chosen for gamma codes. 2.4 times the square of a PQ code is close to the gamma
code that RTX Video HDR started from, so the shaders use that for the luma and
for blending, and convert the result back. The luma pyramid has 16 bits instead
of 8 for PQ and reaches 10000 nits. HLG is used like gamma. Dolby Vision is not
interpolated if the L1 metadata controls the tone mapping.

The same places of ten titles, 6 each, as SDR, after RTX Video HDR, and as a
simulated HDR10 master with highlights up to 1015 nits. Some of these titles
were also used to choose the thresholds. All compared as gamma luma with the
withheld picture, dB and SSIM better than the average of both pictures:

| Input | Between | SSIM | Torn |
|---|---|---|---|
| SDR | 2.69 | 0.031 | 9.47 |
| RTX Video HDR | 2.76 | 0.030 | 9.24 |
| RTX Video HDR, PQ codes used like gamma | 2.76 | 0.024 | 15.03 |
| Simulated HDR10 | 2.37 | 0.034 | 12.67 |
| Simulated HDR10, PQ codes used like gamma | 2.94 | 0.031 | 27.48 |

playbackcheck.py shows 23.976p and 29.97p with RTX Video HDR, and 29.97p HDR10
with passthrough and converted to SDR, at the rate of the display without drops.

No real HDR10 master was available for this, and HLG and Dolby Vision were not
played. PQ adds about 0.04 ms to the 0.59 ms for the first position at
1920x1080 on an RTX A4000.

### Film in interlaced video

Most drama, film and animation in 1080i broadcasts has fewer pictures than the
60 fields per second: 24 pictures that take 3 and 2 fields in turn, or 30 that
take 2 each. `Source/FieldMatcher.*` finds them, puts the two fields of a
picture together again, and hands these pictures to the interpolation instead
of deinterlaced fields. The statistics show "film 24p" or "film 30p".
Video with 60 different fields is deinterlaced to one picture per field as
before. That is already the rate of a 60 Hz display.

Fields of different pictures show combing where something moves. The "comb"
shader measures how far each pixel of the later field lies outside of the range
of its neighbors above and below in the earlier one, at most by as much as it
has changed since the same line was shown last time. So still captions and fine
detail do not count. A block of 16x16 pixels is combed if the mean exceeds 2
code values and half of what the three field pairs before had there, and
strongly combed above 6.

CFilmCadence follows all seven patterns at once, five positions of 3 + 2 fields
and two of 2 fields. A pair that has to match contradicts a pattern if 8 blocks
and 10 % of the last picture changes are combed, or 4 strongly. A pattern is
used after 4 new pictures at the right places, without a contradiction in the
last 10 pairs. That takes at least 5 frames. A single contradiction is
tolerated, its picture is deinterlaced instead. The second one within 10 pairs
ends the pattern before its picture is shown, so combed pictures are not
visible. A scene without motion keeps the pattern.

The pictures are evenly spaced, 2.5 or 2 fields apart. Film with 3 + 2 fields is
shown 1 field after the beginning of the longer pictures, and half a field after that of the
others. Two of the five positions have to wait for the next frame, so
samples are requested up to 2.5 fields earlier than without interpolation.

Broadcasts also send film as whole pictures that are marked as progressive and
shown for 3 and 2 fields in turn (18 of 171 recordings have such parts). Some
encoders change between both kinds all the time, a recording of a film has 41
changes in 53 seconds. The film itself goes on there: in this recording the
pattern was the same after all 20 interlaced parts. So CPulldownTimes counts the
fields between the frames, and CFilmCadence goes on by 2 or 3 fields. Whole
pictures are at positions 0 and 3 of the pattern, and get the same even times as
in interlaced frames. The duration of a picture is a number of fields, because an
average of the last frames is wrong after each change.

The comparison has to be read back before a picture can be put together. That
takes time from the first generated picture, and an integrated GPU may need
several ms. So the time from the arrival of a sample until its pictures can be
drawn is measured, and samples are requested earlier by the longest one lately,
at most 20 ms, plus 3 ms. This is not enough where two samples are needed within
one field, at one of the five positions. So the renderer waits only if the result
decides how the frame is shown, and not longer than until the first picture is due
(at least 2 ms). Otherwise it goes on with the expected picture, and reads the
result with the next frame. On a slow GPU the end of a pattern may be found one
picture too late, which can show one combed picture.

On the integrated GPU of a Ryzen 7 5825U, 359 of 440 results came too late. But that is
not what limits it: without any waiting, as many pictures were skipped (156 in both
runs of 46 s at 3840x2160, against 112 and 144 with the deadline). The GPU itself is
the limit. At the pace of playback it is busy for about 80 % of the time, 34 of the
41.7 ms of each film picture, with a stand-in for the scaling to the screen. Under
full load the same work takes 14 ms, so its clock probably stays low. The pictures
that include the search for the motion take 18 to 35 ms and are finished up to 65 ms
after their turn. Present() blocks then, and the next sample comes too late for its
first picture. Four and five buffers instead of three helped in a window of 960x540
(318 and 278 instead of 712 skipped pictures), but not at 3840x2160 (176 and 132
instead of 156).

Almost all skipped pictures at 3840x2160 follow the one that is put together from two
frames. Timestamps show that its interpolation takes the GPU 28 ms there, about twice as
long as that of the others. Before it the GPU finishes nothing for the renderer for about
11 ms, otherwise it is less than 1 ms. The likely reason is the clock, which drops when
there is less to do, see "Slow GPUs" above. The next Present() returns only after the GPU
has finished this picture, also with free buffers. These numbers and the table below are
from before the search became faster.

So the GPU should not do anything twice or late. The source picture is converted only
for the first picture that is drawn from it. The back buffer, which may still be in use,
is not touched before the interpolation. And the commands are flushed as soon as a
picture is drawn, because the driver kept them until Present(): on an RTX A4000 the GPU
finished 17 to 20 ms after they were given. With the flush it took 1 to 3 ms in two of
five runs, but 10 to 23 ms in the others. Skipped pictures on the Ryzen in 30 s, one run
each:

| Window | Before | Converted once, back buffer later | And flushed | With four buffers | Conversion by shaders |
|---|---|---|---|---|---|
| 3840x2160 | 60 | 62 | 58 | 72 | 80 |
| 960x540 | 416 | 370 | 228 | 248 | 140 |

The last two columns include the flush. The differences at 3840x2160 are not larger than
those between equal runs. In the small window equal runs differed by up to 142 in 46 s, so
only the gain from the flush is clear there. Some hours later the version with the flush
skipped only 2 to 24 pictures, see "Slow GPUs" above. So only runs directly after each
other can be compared.

The result also depends on the display. With two flip buffers the GPU has to wait
until the display no longer needs one of them before it can draw again, and the
comparison is behind that in its queue. On an RTX A4000 with the display on, 54
and 71 of 96 results did not come in time, in two runs of 12 seconds each. With three buffers
it was none in both runs, with four 7 and none. So the renderer uses three while frame
interpolation is on, HDR output already has six. None of this happens while the
display is off, so always measure with the display on. Only the next buffer can
be read, which has the oldest picture. So displayedImage shows the picture again first
during a pause.

It does not wait for whole pictures. These are frames with 3 and 2 fields in turn
that are marked as progressive, or after 10 marks in a row any frames whose
fields do not contradict. The marks alone are not enough: 17 % to 25 % of the
frames after 10 and more marks had some combing, mostly in a few animation
recordings.

It needs the D3D11 video processor and NV12, P010 or P016.
Single steps show deinterlaced fields as without interpolation.

The renderer does not know what comes next, so the fit was compared with one over
whole excerpts, from 286 places in recordings of 1080i broadcasts. The thresholds were
chosen with the first half:

| Places | Film found | After the first second | Film with another pattern | Pictures refused |
|---|---|---|---|---|
| 143 used for the choice | 84.9 % | 91.0 % | 6.9 % | 1.3 % |
| 143 others | 83.2 % | 90.5 % | 8.6 % | 1.5 % |

26 % and 30 % of the fields that the whole excerpts did not assign to a pattern were
used as film too. The places looked at were almost still, or had 30 pictures.

The component itself was run on 71 places in 24 recordings, 7045 frames. 53 % of
them were used as film, and up to several hundred of the 6000 to 8000 blocks of a frame
were combed on average before. The restored pictures had none in most places, and at most 15.

playbackcheck.py shows film with both patterns at the rate of the display, with
steps of the same length, without drops and without going back, from memory and
from D3D11 textures of the decoder. Where film and video follow each other, about
5 frames are shown as deinterlaced fields until the film is found. That also happens
after a lost sample. The clips soft24.ts and mixed.ts contain film as whole
pictures, the second one in turn with the other kinds. In switching.ts both kinds of
the same film follow each other 86 times in 60 seconds. "detection" delays the
result of the comparison by up to 14 ms as a slow GPU would do. It expects that no
generated pictures get lost, and that the gaps between the pictures stay the same at
the changes. matchercheck.py checks such changes as well, also without motion
before the first one.

The comparison takes 0.33 ms for each frame of 1920x1080 on an RTX A4000,
including the wait for the result, if nothing else is in the queue of the GPU.
Live television was not tested.

The next step is regional or tracked history, the gain over adaptive is small.
