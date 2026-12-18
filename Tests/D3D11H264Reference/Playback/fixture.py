"""Generate deterministic HEVC Main10 inputs from the static MPEG-2 test chart."""
import av
from fractions import Fraction

with av.open("chart4.ts") as src:
    yuv = next(src.decode(video=0)).reformat(format="yuv420p10le").to_ndarray()

for name, tags in {
    "sdr10": "colorprim=bt709:transfer=bt709:colormatrix=bt709",
    "hdr10": "colorprim=bt2020:transfer=smpte2084:colormatrix=bt2020nc:hdr10=1:max-cll=1000,400:master-display=G(13250,34500)B(7500,3000)R(34000,16000)WP(15635,16450)L(10000000,1)",
    "hlg": "colorprim=bt2020:transfer=arib-std-b67:colormatrix=bt2020nc",
}.items():
    with av.open(name+".ts","w",format="mpegts") as dst:
        enc = dst.add_stream("libx265",rate=Fraction(30,1))
        ctx = enc.codec_context
        ctx.width,ctx.height,ctx.pix_fmt = 960,540,"yuv420p10le"
        ctx.options = {"preset":"ultrafast","x265-params":"pools=3:log-level=error:keyint=15:repeat-headers=1:"+tags}
        for i in range(150):
            f = av.VideoFrame.from_ndarray(yuv,format="yuv420p10le")
            f.pts = i
            dst.mux(enc.encode(f))
        dst.mux(enc.encode(None))
    with av.open(name+".ts") as check:
        f=next(check.decode(video=0))
        print(name,f.format.name,f.color_trc,f.color_primaries)
