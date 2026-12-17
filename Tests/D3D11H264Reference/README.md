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
