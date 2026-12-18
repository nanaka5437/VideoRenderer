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

`Source/FrameInterpolator.*` is the /DADAPTIVE algorithm without any history,
applied to the converted RGB picture before scaling and subtitles. It is off
by default and has no dialog item yet. Set the DWORD `FrameInterpolation` to 1
under `HKCU\Software\MPC-BE Filters\MPC Video Renderer` and reopen the player.

Progressive SDR sources are doubled on D3D11 if the display refreshes at
least twice as often. Other sources are shown as before, with the reason in
the statistics. A midpoint needs the next source picture. Source pictures
are therefore shown half a frame later, and audio is not delayed to match.
Pictures after a seek or a gap and pictures shown while paused or stepping
are source pictures. If drawing two pictures takes too long, the midpoint
is left out. D3D11 video processor scaling, including Super Resolution,
is not used while the setting is on, even if the source is not doubled.

Build the x64 Release renderer first, it creates the memc_*.h files. Then, in
a scratch directory with memc.exe built with /DADAPTIVE:

```bat
set REPO=C:\path\to\VideoRenderer
set TEST=%REPO%\Tests\D3D11FrameInterpolation
set CL=/nologo /std:c++20 /MT /EHsc /O2 /DUNICODE /D_UNICODE /DNDEBUG /D_CRT_SECURE_NO_WARNINGS /I%REPO%\Include
cl /DNOMINMAX /I%REPO%\_obj\Release_x64\MpcVideoRenderer %TEST%\component.cpp %REPO%\Source\DX11Helper.cpp
python %TEST%\componentcheck.py component.exe memc.exe recording.ts 0.46
component.exe 1920 1080 in.bgra
cl /I%REPO%\Source %TEST%\playback.cpp
python %TEST%\playbackcheck.py playback.exe %REPO%\_bin\Filter_x64\MpcVideoRenderer64.ax LAV-x64-folder
```

componentcheck.py compares both implementations with withheld pictures.
Without an output file component.exe prints GPU times. playbackcheck.py
plays through LAV Filters with a redirected registry. It reads the position
of a moving bar from every presented back buffer and checks order, rate,
delay, pause, seek, stepping, snapshots and overload. It needs a 60 Hz
display and an otherwise idle computer. Use
`../D3D11H264Reference/Playback/regression.py` to compare the output with
the setting off against an older build.
