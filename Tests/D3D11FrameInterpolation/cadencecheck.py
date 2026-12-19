"""Check known cadences and transitions on the D3D11 device."""
from pathlib import Path
import numpy as np
import subprocess
import tempfile
import shutil

def run(rate, frames, w,h):
    with tempfile.TemporaryDirectory(dir='.') as tmp:
        root=Path(tmp)
        shutil.copyfile('memc.hlsl',root/'memc.hlsl')
        (root/'source.nv12').write_bytes(b''.join(frames))
        subprocess.run([str(Path('memc.exe').resolve()),'--temporal',str(rate),
                        '--stream',str(w),str(h)],cwd=root,check=True)
        data=np.fromfile(root/'doubled.nv12','u1').reshape(-1,h*3//2,w)
        assert len(data)==2*len(frames)-1
        assert all(x.tobytes()==y for x,y in zip(data[::2],frames))
        trace=np.fromfile(root/'cadence.bin','<f4').reshape(-1,4)
        assert len(trace)==len(frames)-1
        return trace,data[1::2]

def test():
    h,w=238,426
    y=np.random.default_rng(348).integers(80,176,(h,w),dtype='u1')
    uv=bytes([128])*(w*h//2)
    def frame(s):
        return np.roll(y,s,axis=1).tobytes()+uv
    for rate,fps in [(60,24),(60,30),(60,60),(30,24),(30,30),(24,24),(30,10),(60,0)]:
        frames=[frame(8*(i*fps//rate)) for i in range(41)]
        trace,mid=run(rate,frames,w,h)
        assert np.all(trace[:9,0]==0)
        assert np.all(trace[9:,0]==(fps if fps>=24 else 0)),trace
        assert np.all(trace[9:,1]==int(fps==10))
        if fps==10:
            assert all(mid[k].tobytes()==frames[k] for k in range(10,40))
        if fps==rate:
            ref=np.frombuffer(frame(4),'u1').reshape(-1,w)
            assert np.abs(mid[0,16:h-16,24:-24].astype('f')-ref[16:h-16,24:-24]).mean()<5
        print('PASS',rate,fps)
    black=bytes([16])*(w*h)+uv
    frames=[frame(8*i) for i in range(15)]+[black]*3+[frame(8*(i//2)) for i in range(20)]
    trace,mid=run(60,frames,w,h)
    assert trace[13,0]==60 and trace[14,3]==0 and trace[17,3]==0
    assert mid[14].tobytes()==frames[14] and trace[-1,0]==30
    print('PASS cut and relock')

if __name__=='__main__':
    test()
