import numpy as np

from broadcast_quality import SIZES
for w,h in SIZES:
    dims = (44 if w==1440 else 16, 2*h, 2*w)
    old=np.memmap(f"b{w}.sr",dtype="u1",mode="r",shape=(dims[0],2,*dims[1:]))
    new=np.memmap(f"b{w}.adaptive",dtype="u1",mode="r",shape=(dims[0],3,*dims[1:]))
    if not all(np.array_equal(x,y[:2]) for x,y in zip(old,new)):
        raise ValueError(f'Baseline mismatch at {w}x{h}')
    print(w,"same")
    if w!=1440:continue
    # Sample independent non-overlapping classification bins on native images.
    src=np.memmap(f"b{w}.lr",dtype="u1",mode="r",shape=(44,h,w))
    bins=[]
    for inp,(lite,tv,adapt) in zip(src[16:],new[16:]):
        patch=np.lib.stride_tricks.sliding_window_view(inp,(5,5))[::5,::5].astype("f")
        gx=np.diff(patch,axis=3); gy=np.diff(patch,axis=2)
        n=np.abs(np.diff(gx,axis=2)).mean((2,3))
        e=np.abs(gx.mean((2,3)))+np.abs(gy.mean((2,3)))
        delta=np.abs(adapt[4:-4:10,4:-4:10].astype(float)-lite[4:-4:10,4:-4:10])
        bins.append(np.stack([n,e,delta]).reshape(3,-1))
    n,e,d=np.hstack(bins)
    for label,m in [('flat',(n<2)&(e<2)),('busy',(n>=5)&(e<2)),('edge',e>=10)]:
        print(label,m.sum(),d[m].mean())
