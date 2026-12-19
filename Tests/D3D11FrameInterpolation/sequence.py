"""Prepare independent continuous clips and retained references."""
import sys
from pathlib import Path
from io import BytesIO
import av
from prepare import SIZES,nv12

def extract(path):
    with path.open('rb') as f:
        f.seek(int(path.stat().st_size*.46)//188*188)
        buf=f.read(24*1024**2)
    with av.open(BytesIO(buf),format='mpegts') as src:
        st=max(src.streams.video,key=lambda s:s.codec_context.width*s.codec_context.height)
        graph=av.filter.Graph()
        seq=[]
        for i,frame in enumerate(src.decode(st)):
            if i<10: continue
            if frame.is_corrupt: raise ValueError("corrupt")
            if i==10:
                graph.link_nodes(graph.add_buffer(template=frame),
                                 graph.add("bwdif","mode=send_field:parity=auto:deint=all"),
                                 graph.add("buffersink"))
                graph.configure()
            graph.push(frame)
            while len(seq)<189:
                try: seq.append(graph.pull())
                except av.error.BlockingIOError: break
            if len(seq)==189:break
        pics=seq[8:]
        assert len(pics)==181 and all(abs(b.time-a.time-1001/60000)<.0001 for a,b in zip(pics,pics[1:]))
        return pics

if __name__=='__main__':
    if len(sys.argv)!=7: raise SystemExit('Supply six TS in prepare.py order')
    for i,path in enumerate(sys.argv[1:]):
        pics=extract(Path(path))
        for w,h in SIZES:
            with open(f'{w}.seq','ab' if i else 'wb') as out:
                for pic in pics[:61]:
                    out.write(nv12(pic,w,h))
        with open('long.seq','ab' if i else 'wb') as out:
            for pic in pics: out.write(nv12(pic,1440,1080))
        print('clip',i,'complete',flush=True)
