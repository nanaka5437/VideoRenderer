"""Verify the raw NV12 stream interface with synthetic and real consecutive frames."""
from pathlib import Path
from io import BytesIO
import av
import numpy as np
import sys
import subprocess
import shutil
import tempfile
from prepare import nv12
from score import score,db


def run(exe,frames,w,h):
    with tempfile.TemporaryDirectory(dir='.') as tmp:
        root=Path(tmp)
        (root/'source.nv12').write_bytes(b''.join(frames))
        shutil.copyfile('memc.hlsl',root/'memc.hlsl')
        subprocess.run([exe,'--stream',str(w),str(h)],cwd=root,check=True)
        pictures=np.memmap(root/'doubled.nv12',mode='r',dtype='u1').reshape(-1,h*3//2,w)
        assert len(pictures)==2*len(frames)-1
        assert all(x.tobytes()==y for x,y in zip(pictures[::2],frames))
        inserted=pictures[1::2].copy()
        del pictures
        return inserted


def synthetic(exe):
    h,w=238,426
    rng=np.random.default_rng(4321)
    y=rng.integers(80,175,(h,w),dtype='u1')
    uv=rng.integers(80,175,(h//2,w//2,2),dtype='u1')
    def picture(shift):
        return np.roll(y,shift,axis=1).tobytes()+np.roll(uv,shift//2,axis=1).tobytes()
    a,b=picture(0),picture(8)
    black=bytes([16])*y.size+bytes([128])*uv.size
    mids=run(exe,[a,a,b,black,black],w,h)
    assert mids[0].tobytes()==a and mids[2].tobytes()==b and mids[3].tobytes()==black
    ref=np.frombuffer(picture(4),'u1').reshape(-1,w)
    crop=np.s_[16:h-16,24:-24]
    err=np.abs(mids[1][crop].astype('f')-ref[crop]).mean()
    print("horizontal translation interior MAE",err)
    assert err<5


def recorded(exe,path,fraction):
    with path.open('rb') as f:
        f.seek(int(path.stat().st_size*fraction)//188*188)
        buf=f.read(24*1024**2)
    with av.open(BytesIO(buf),format='mpegts') as src:
        st=max(src.streams.video,key=lambda s:s.codec_context.width*s.codec_context.height)
        graph=av.filter.Graph()
        seq=[]
        for i,frame in enumerate(src.decode(st)):
            if i<10: continue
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
        w,h=1440,1080
        allpics=[nv12(pic,w,h) for pic in pics]
    middle=run(exe,allpics[::2],w,h)
    orig=np.frombuffer(b''.join(allpics),'u1').reshape(-1,h*3//2,w)
    results=[]
    for i,img in enumerate(middle):
        a,ref,b=orig[2*i:2*i+3]
        avg=((a.astype('u2')+b+1)//2).astype('u1')
        results.append([score(x,ref,h) for x in (a,avg,img)])
    for name,values in zip(('hold','blend','memc'),np.mean(results,axis=0)):
        print(name,'pooled PSNR, SSIM, MAE, UV MAE:',db(values[0]),*values[1:])


if __name__=='__main__':
    exe=str(Path('memc.exe').resolve())
    synthetic(exe)
    for path in sys.argv[1:]:
        recorded(exe,Path(path),.46)
