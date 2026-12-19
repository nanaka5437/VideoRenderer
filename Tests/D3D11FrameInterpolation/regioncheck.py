"""Synthetic mixed cadence in the same picture, including partial edge tiles."""
from pathlib import Path
import shutil
import subprocess
import tempfile
import numpy as np

def check(hz,rates):
    h=190
    w=192*len(rates)
    rng=np.random.default_rng(419)
    tex=rng.integers(70,181,(len(rates),h,192),dtype='u1')
    def frame(t):
        return np.hstack([np.roll(pic,8*(t*f//hz),axis=1)
                          for pic,f in zip(tex,rates)])
    frames=[frame(t) for t in range(41)]
    uv=bytes([128])*(w*h//2)
    raw=[x.tobytes()+uv for x in frames]
    raw.append(bytes([16])*(w*h)+uv)
    with tempfile.TemporaryDirectory(dir='.') as tmp:
        root=Path(tmp)
        shutil.copyfile('memc.hlsl',root/'memc.hlsl')
        (root/'source.nv12').write_bytes(b''.join(raw))
        subprocess.run([str(Path('memc.exe').resolve()),'--regional',str(hz),
                        '--stream',str(w),str(h)],cwd=root,check=True)
        images=np.fromfile(root/'doubled.nv12','u1').reshape(-1,h*3//2,w)
        state=np.fromfile(root/'regions.bin','<f4').reshape(-1,(h+63)//64,1+w//64,4)
    assert len(images)==2*len(raw)-1 and len(state)==len(raw)-1
    assert all(x.tobytes()==y for x,y in zip(images[::2],raw))
    assert np.all(state[-1,:,1:,3]==0) and images[-2].tobytes()==raw[-2]
    for i,f in enumerate(rates):
        band=state[9:40,:,1+3*i:4+3*i]
        label=f if f>=24 else (0 if f else -1)
        assert np.all(band[...,0]==label),(hz,f,np.unique(band[...,0]))
        assert np.all(band[...,1]==int(0<f<24))
        x=192*i
        roi=np.s_[32:h-32,x+48:x+144]
        for t in range(10,40):
            mid=images[2*t+1][roi]
            if f==hz:
                ref=np.roll(tex[i],8*t+4,axis=1)[32:h-32,48:144]
                assert np.abs(mid.astype('f')-ref).mean()<5
            if f<24:
                assert np.array_equal(mid,frames[t][roi]),(f,t)
    print("PASS",hz,rates)

if __name__=='__main__':
    check(60,[60,24,30,12,0])
    check(30,[30,24,10,0])
