# Anime4K upscaling

The upscaling methods Anime4K A, B and C run the networks of
[Anime4K](https://github.com/bloc97/Anime4K), size M, in compute shaders. The
fork https://github.com/Tama47/Anime4K has the same files.

| Method | Networks | For |
|---|---|---|
| A | Restore, then Upscale x2 | blurred lines, most 1080p animation |
| B | Restore Soft, then Upscale x2 | aliasing and ringing, most 720p animation |
| C | Upscale and Denoise x2 | pictures with few defects |

All of them include Clamp Highlights, as the authors recommend. They need
Direct3D 11 with feature level 11_0, 8-bit SDR video, and more than 1.2 times the
size in both directions, otherwise Catmull-Rom is used. Below 4 times the size the
picture is doubled once, from there on twice. The usual upscaling or downscaling
shaders do the rest.

With frame interpolation the lines are repaired once for each source picture,
before the interpolation. Only the enlargement runs for every shown picture. The
highest luma for Clamp Highlights travels in the alpha channel, also through the
interpolation, and is applied once at the end. Without that A differed from the
original by up to 65 of 255 steps at single pixels.

## Weights

```bat
python convert.py Anime4K-folder ..\..\Source\Anime4KModels\weights.h
```

## Tests

Build the x64 Release renderer first, it creates the a4k_*.h files. Then, in a
scratch directory:

```bat
set REPO=C:\path\to\VideoRenderer
set TEST=%REPO%\Tests\Anime4K
set CL=/nologo /std:c++20 /MT /EHsc /O2 /DUNICODE /D_UNICODE /DNDEBUG /D_CRT_SECURE_NO_WARNINGS /I%REPO%\Include
cl /DNOMINMAX /I%REPO%\_obj\Release_x64\MpcVideoRenderer %TEST%\component.cpp %REPO%\Source\Anime4K.cpp %REPO%\Source\CnnUpscaler.cpp %REPO%\Source\DX11Helper.cpp
python %TEST%\componentcheck.py component.exe Anime4K-folder
component.exe
python %TEST%\playbackcheck.py playback.exe %REPO%\_bin\Filter_x64\MpcVideoRenderer64.ax LAV-x64-folder component.exe
```

playback.exe is described in ../D3D11FrameInterpolation/README.md.

componentcheck.py runs the original GLSL files unchanged in OpenGL and compares
the results with those of the renderer's class, on drawings and noise. Largest
differences in steps of 8 bits: single networks 0.25, A, B and C with x2 0.62.
With x4 the average is below 0.1, but single pixels differ by up to 10, because
the highest luma is interpolated twice instead of once. Without that limit the
difference is below 1 with x4, too.

playbackcheck.py plays clips in the renderer and compares paused pictures with
those of component.exe: x2 and x4, with and without frame interpolation, rotated, and with
internal formats of 10 and 16 bits. It also checks when Catmull-Rom has to be
used, and that no pictures are lost while playing.

## GPU time

RTX A4000, ms per picture under full load, `component.exe` without arguments.
CNN Broadcast is the time without combining luma and chroma.

| Source | Restore | Upscale | Upscale and Denoise | second x2 | CNN Broadcast |
|---|---:|---:|---:|---:|---:|
| 720x480 | 0.27 | 0.28 | 0.30 | 1.0 | 0.56 |
| 1280x720 | 0.68 | 0.70 | 0.76 | 2.5 | 1.5 |
| 1440x1080 | 1.1 | 1.1 | 1.2 | 4.9 | 2.5 |
| 1920x1080 | 1.4 | 1.3 | 1.5 | 6.7 | 3.4 |

These are averages of two runs that differ by up to 25 %, because the clock
varies with the power limit. Measure with several pictures in flight as
component.exe does. If the GPU waits for every single picture it lowers its clock,
and the same work took up to nine times as long.

While playing 1920x1080 in 3840x2160 the driver chose 600 to 850 MHz with 22 to 32 %
load for all three methods, both with 24 pictures per second interpolated to 60 and
with 60 source pictures per second. No pictures were dropped. The board took 41 to
47 W instead of 25 W with Catmull-Rom, and up to 200 MiB more memory was used.
