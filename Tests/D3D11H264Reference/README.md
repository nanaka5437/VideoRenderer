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
