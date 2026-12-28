# CNN playback test

Build the Release x64 filter from the solution. The renderer embeds the shaders
using Windows SDK fxc and shares the three trained headers in the Source/CnnModels
directory. No external weights are needed at runtime.

On the main property page choose D3D11 and Upscaling → CNN Lite, CNN Broadcast
or CNN Adaptive. Apply while playing. Each CNN replaces VP scaling, retaining
the user's VP preference for ordinary modes. The compute shader processes
8-bit SDR after conversion/deinterlacing, predicts 2x luma, then recombines it
with linearly sampled chroma at the destination resolution. It needs FL11,
at least one growing dimension and no shrinking dimension. Unsupported
upscales fall back to Catmull-Rom on the shader path. D3D9 uses existing scaling.
Use the scaling stats or the CNN passes counter in GetVideoProcessorInfo to
verify dispatch. The counter also counts redraws and displayed-image requests.

## Reproduce

From this folder in an x64 MSVC developer prompt, with x64 LAV installed,
run in a scratch directory for the captures. Use absolute paths for the filter,
LAV folder and TS. For example, build here and then run the executable from scratch.

```bat
cl /nologo /std:c++20 /MT /EHsc /O2 /DUNICODE /D_UNICODE /I"..\..\..\Source" /I"..\..\..\Include" play.cpp
play.exe "D:\path\MpcVideoRenderer64.ax" "C:\Program Files (x86)\LAV Filters\x64" "D:\recording.ts" 3840 2160 6 full
```

The last four arguments are width, height, seconds per mode and output prefix.
Zero captures only. Negative seconds start with VP scaling enabled. Use a fresh
prefix to keep previous DIBs. Use 1440x1080i recordings with prefixes anime
(1920x1080 output), cook (3840x2160), and a 1920x1080i recording with prefix
full (3840x2160). The scoring script uses those names to infer input width.
No recordings or captures are in Git.

The host loads filters directly, connects only video in a hidden window and
uses the actual main property page via a proxy that suppresses settings writes.
It captures displayedImage while paused at 42% duration. For timing it runs
the graph, applies each mode, seeks back, warms up for 1.8 s, starts PDH and
records IQualProp deltas and second-field drops. GPU numbers sum per-process
Windows GPU Engine counters by engine type. This includes video processing
and rendering. These are paced playback measurements, not throughput limits
or physical display timing. Repeating the same section does not test long-term
stability, audio sync, subtitles or different content throughout a recording.

## Quality

With NumPy, SciPy, Pillow and PyAV, use the parent broadcast_quality.py prepare
command with four 1440x1080 TS paths to make b1440.ref. In that working
directory run chart.py then run play.exe twice on chart4.ts and chart15.ts,
with 1920 1080 0 and prefixes chart4 and chart15. Run
`python score_play.py anime cook full chart4 chart15` with script paths as needed.

The static charts are a 2x2 montage from decoded footage reduced to 960x540
and encoded as MPEG-2 at fixed Q. PSNR and Gaussian SSIM compare displayed
BT.709 luma with the reference before this additional degradation. Native
scores report excess absolute luma steps on nominal 8-pixel boundaries vs
halfway positions, averaged over both axes, then mean horizontal absolute
difference. Both can reflect actual detail or noise. Neither establishes
fidelity without a reference. All scores are for one paused frame per clip.

## Local playback sample

RTX A4000, Release x64, LAV, 8-bit MPEG-2 interlaced recordings, VP
deinterlacing at double rate. The recorded videos A, B, C correspond to
anime, cook, full above. See bench.csv for all 36 intervals, 6 seconds each.
The first timing run preceded the extra paused repaint in the capture code.
Timing always starts after a fresh seek and warmup. All intervals had zero
renderer drops and zero second-field drops during measurement. Two second
fields were dropped outside the measured interval in one run. Clocks were
not locked. For example, Broadcast on C ranged from 12.64 to 21.40% 3D.
Do not interpret small differences as a speed ranking.

```
clip     mode   grid excess / X gradient (recordings), PSNR / SSIM (charts)
anime 2 0.92247 2.43533
anime 6 1.28845 2.63112
anime 7 0.50078 2.31852
anime 8 0.58406 2.33937
cook 2 0.27760 1.40718
cook 6 0.29204 1.65115
cook 7 0.17312 1.38338
cook 8 0.17160 1.40717
full 2 0.16013 1.55508
full 6 0.17054 1.69816
full 7 0.05477 1.45983
full 8 0.04638 1.47861
chart4 2 26.09658 0.87319
chart4 6 27.26561 0.88410
chart4 7 26.74854 0.88804
chart4 8 26.71758 0.88777
chart15 2 24.52775 0.79453
chart15 6 24.90147 0.78989
chart15 7 25.14996 0.82068
chart15 8 25.03474 0.81699
```

Modes 2, 6, 7 and 8 are Catmull-Rom, Lite, Broadcast and Adaptive respectively.

## Pre-merge regression suite

Build play.cpp as above. In a fresh scratch directory with chart4.ts from chart.py,
use PyAV with libx265 to create three synthetic Main10 signal variants. They
exercise transfer flags and bypass behavior, not HDR mastering accuracy.
Use full paths for the binaries and LAV folder.

```bat
python "%TEST%\Playback\fixture.py"
python "%TEST%\Playback\regression.py" play.exe baseline.ax candidate.ax "C:\Program Files (x86)\LAV Filters\x64"
```

TEST points to Tests\D3D11H264Reference. The baseline is a build with the six
original upscalers or one with the three CNN modes, but without Anime4K. The
candidate must expose all twelve. The test host selects
D3D9 or D3D11 at filter construction using a process-local HKCU override
backed by a temporary volatile test key. It verifies the active renderer,
disables dithering and HDR passthrough, and repaints the swap chain before
reading the back buffer. The VP test returns to Catmull-Rom after the CNN
modes to check restoration. The comparison requires identical RGB
including HLG. Run only on a machine with working D3D9,
D3D11 and LAV 10-bit decoding. Check the log for P010 (30313050).
