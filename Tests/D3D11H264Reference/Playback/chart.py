"""Build reference-backed MPEG-2 TS from the four local evaluation pictures."""
import av
from fractions import Fraction
import numpy as np
from PIL import Image
from scipy.ndimage import gaussian_filter

images=np.memmap('b1440.ref',dtype='u1',mode='r',shape=(4,2160,2880))
ref=np.block([[np.asarray(Image.fromarray(images[2*i+j]).resize((960,540),Image.Resampling.LANCZOS))
               for j in range(2)] for i in range(2)])
ref=np.clip(ref,16,235)
ref.tofile('playref.y')
plane=gaussian_filter(ref.astype('f'),0.7,mode='nearest').reshape(540,2,960,2).mean(axis=(1,3))
yuv=np.full((810,960),128,dtype='u1')
yuv[:540]=np.rint(plane)
for q in (4,15):
    with av.open(f'chart{q}.ts','w',format='mpegts') as out:
        stream=out.add_stream('mpeg2video',rate=Fraction(30000,1001))
        stream.width=960
        stream.height=540
        stream.pix_fmt='yuv420p'
        cc=stream.codec_context
        cc.gop_size=12
        cc.max_b_frames=2
        cc.qmin=cc.qmax=q
        cc.flags|=av.codec.context.Flags.qscale
        cc.global_quality=118*q
        for i in range(180):
            f=av.VideoFrame.from_ndarray(yuv,format='yuv420p')
            f.pts=i
            out.mux(stream.encode(f))
        out.mux(stream.encode(None))
