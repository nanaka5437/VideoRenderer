"""Exercise history transport across fixed regions, occlusions and cuts."""
from pathlib import Path
import shutil
import subprocess
import tempfile
import numpy as np


def run(seq):
    h,w=seq[0].shape
    uv=bytes([128])*(w*h//2)
    with tempfile.TemporaryDirectory(dir='.') as folder:
        root=Path(folder)
        shutil.copyfile("memc.hlsl",root/"memc.hlsl")
        raw=[a.tobytes()+uv for a in seq]
        (root/"source.nv12").write_bytes(b''.join(raw))
        subprocess.run([str(Path('memc.exe').resolve()),'--tracked','30','--stream',str(w),str(h)],cwd=root,check=True)
        result=np.fromfile(root/'doubled.nv12','u1').reshape(-1,h*3//2,w)
        trace=np.fromfile(root/'tracks.bin','<f2').reshape(-1,(h+7)//8,(w+7)//8,4)
    assert len(result)==2*len(seq)-1 and len(trace)==len(seq)-1
    assert all(a.tobytes()==b for a,b in zip(result[::2],raw))
    return trace,result[1::2,:h]


def test():
    rng=np.random.default_rng(424)
    h,w=238,426
    texture=rng.integers(60,196,(96,128),dtype='u1')
    def frame(x):
        a=np.full((h,w),123,'u1')
        a[64:160,x:x+128]=texture
        return a
    # A leading patch crosses previously still background. Its last ten
    # observations should follow the patch, not the fixed screen location.
    positions=[16+8*i for i in range(23)]
    seq=[frame(x) for x in positions]
    covered=seq[-1].copy()
    covered[64:160,positions[-1]:positions[-1]+128]=210
    tr,mid=run(seq+[covered,np.full_like(covered,16)])
    hits=[]
    for i,x in enumerate(positions[10:],start=9):
        roi=tr[i,10:18,x//8+10:x//8+13]
        hits.append(((roi[...,0]==-8)&(roi[...,2]==10)&(roi[...,3]==1023)).mean())
    print('ten moving updates on patch',np.mean(hits))
    assert np.mean(hits)>.85
    assert (tr[-2,10:18,26:38,2]<=1).mean()>.9
    assert np.all(tr[-1,:,:,2:]==0) and np.array_equal(mid[-1],covered)
    assert np.all(tr[10,3:5,3:6,3]==0)
    # A slower pan with a periodic hold. Test the propagated history and
    # compare with the known four advancing intervals out of every five.
    a=rng.integers(75,175,(h,w),dtype='u1')
    pos=[2*(i*4//5) for i in range(31)]
    tr,mid=run([np.roll(a,x,axis=1) for x in pos])
    for i in range(9,len(tr)):
        mask=sum(int(pos[i-j+1]!=pos[i-j])<<j for j in range(10))
        assert (tr[i,4:-4,6:-6,3]==mask).mean()>.9
    print("PASS hold pattern, cut, cover and translation")


if __name__=='__main__':
    test()
