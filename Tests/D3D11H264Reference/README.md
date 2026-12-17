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
