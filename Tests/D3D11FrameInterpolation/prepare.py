"""Prepare paired 8-bit 4:2:0 images, retaining the middle frame only for scoring."""
from io import BytesIO
from pathlib import Path
import json
import sys
import av
import numpy as np

SIZES = [(720,480),(960,540),(1280,720),(1440,1080),(1920,1080),(2560,1440),(3840,2160)]
FRACTIONS = (.21,.46,.73)


def decode(path, fraction):
    with open(path, "rb") as file:
        file.seek(int(path.stat().st_size*fraction)//188*188)
        data = file.read(20*1024**2)
    with av.open(BytesIO(data), format="mpegts", options={"err_detect":"ignore_err"}) as src:
        st = max(src.streams.video, key=lambda s:s.codec_context.width*s.codec_context.height)
        stream = st.codec_context
        graph = av.filter.Graph()
        pics = []
        for i, frame in enumerate(src.decode(st)):
            if i < 10: continue
            if frame.is_corrupt: raise ValueError("corrupt picture")
            if i == 10:
                graph.link_nodes(graph.add_buffer(template=frame),
                                 graph.add("bwdif","mode=send_field:parity=auto:deint=all"),
                                 graph.add("buffersink"))
                graph.configure()
                meta = [stream.name,frame.width,frame.height,frame.interlaced_frame]
            graph.push(frame)
            while True:
                try: pic = graph.pull()
                except av.error.BlockingIOError: break
                pics.append(pic)
                if len(pics)==15:
                    seq=pics[8:13]
                    if not all(abs(b.time-a.time-1001/60000)<.0001 for a,b in zip(seq,seq[1:])):
                        raise ValueError("unexpected timestamps")
                    return meta,seq
    raise ValueError("short clip")


def nv12(pic,w,h):
    yuv=pic.reformat(w,h,'yuv420p',interpolation='BICUBIC').to_ndarray()
    return yuv[:h].tobytes()+yuv[h:].reshape(2,-1).T.tobytes()


def prepare(files):
    meta=[]
    for w,h in SIZES:
        for suffix in ('pair','ref'):
            Path(f'{w}.{suffix}').write_bytes(b'')
    for index,path in enumerate(files):
        for frac in FRACTIONS:
            info,seq=decode(path,frac)
            print(index,frac,info,flush=True)
            meta.append([index,frac,*info])
            for w,h in SIZES:
                ims=[nv12(seq[i],w,h) for i in [0,1,2,4]]
                with open(f'{w}.pair','ab') as p,open(f'{w}.ref','ab') as r:
                    p.write(ims[0]+ims[2]+ims[0]+ims[3])
                    r.write(ims[1]+ims[2])
    Path("clips.json").write_text(json.dumps(meta))


if __name__=="__main__":
    prepare(list(map(Path,sys.argv[1:])))
