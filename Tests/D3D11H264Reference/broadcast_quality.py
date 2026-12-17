"""Prepare and score the D3D11 implementations using four held-out TS files."""
from pathlib import Path
import sys
import numpy as np
from PIL import Image
from broadcast import low, mpeg
from tsclips import clip

SIZES=[(720,480),(960,540),(1280,720),(1440,1080),(1920,1080),(2560,1440)]
CASES=[("clean",0.85,0,0),("light",0.85,0,4),("heavy",0.85,0,15),("sharp",0.5,0.35,8)]
FRAMES=[0,2,3,5]


def prepare(paths):
    clips=[clip(Path(p),0.42) for p in paths]
    assert all(a.shape==(7,1080,1440) for a in clips)
    for w,h in SIZES:
        print("prepare",w,flush=True)
        # The clean comparison target is the decoded source before our extra degradation.
        refs=[np.stack([np.asarray(Image.fromarray(f).resize((2*w,2*h),Image.Resampling.LANCZOS))
                        for f in a]) for a in clips]
        with open(f"b{w}.ref","wb") as ref, open(f"b{w}.lr","wb") as lr:
            for seq,n in zip(refs,FRAMES):
                seq[n].tofile(ref)
            for name,sigma,sharp,q in CASES:
                for seq,n in zip(refs,FRAMES):
                    reduced=low(seq,sigma,sharp)
                    if q:
                        reduced,types=mpeg(reduced,q)
                        print(name,types[n],end=" ")
                    reduced[n].tofile(lr)
            if w==1440:
                for a in clips:
                    a.tofile(lr)
        print()


def native(out):
    # 8 LR samples span 16 HR pixels. Use even phases for symmetric grid comparisons.
    x=out[::2,::2].astype(np.float32)
    gaps=[]
    for a in (x,x.T):
        diff=np.abs(np.diff(a,axis=1))
        gaps.append(diff[:,7::8].mean()-0.5*(diff[:,3::8].mean()+diff[:,4::8].mean()))
    return np.mean(gaps), np.abs(np.diff(out.astype(np.float32),axis=1)).mean()


def score(w,h,adaptive=False):
    import torch
    torch.backends.cudnn.allow_tf32=False
    t=torch.arange(-5,6,dtype=torch.float32,device="cuda")
    kernel=torch.softmax(-0.5*(t/1.5)**2,dim=0)

    def metrics(ref,out):
        x,y=[torch.as_tensor(a,device="cuda",dtype=torch.float32) for a in (ref,out)]
        psnr=10*torch.log10(255**2/((x-y)**2).mean())
        def blur(a):
            b=torch.nn.functional.conv2d(a[None,None],kernel.view(1,1,1,11))
            return torch.nn.functional.conv2d(b,kernel.view(1,1,11,1))
        u,v=blur(x),blur(y)
        c1,c2=2.55**2,7.65**2
        ssim=((2*u*v+c1)*(2*(blur(x*y)-u*v)+c2)/
              ((u*u+v*v+c1)*(blur(x*x)-u*u+blur(y*y)-v*v+c2)))
        return psnr.item(),ssim.mean().item()

    from scipy.ndimage import maximum_filter,minimum_filter
    refs=np.fromfile(f"b{w}.ref",dtype=np.uint8).reshape(4,2*h,2*w)
    count=3 if adaptive else 2
    ext="adaptive" if adaptive else "sr"
    with open(f"b{w}.{ext}","rb") as f:
        def outputs():
            return np.fromfile(f,dtype=np.uint8,count=count*4*w*h).reshape(count,2*h,2*w)
        # Near high contrast borders, select locally flat pixels outside the edge.
        masks=[]
        for r in refs:
            spread=lambda k: maximum_filter(r,size=k)-minimum_filter(r,size=k)
            masks.append((spread(3)<8)&(spread(13)>40))
        for name,*_ in CASES:
            values=[]
            for r,mask in zip(refs,masks):
                line=[]
                for im in outputs():
                    err=np.abs(im.astype(np.float32)-r)
                    boundary=0.5*(err[:,::16].mean()+err[::16].mean())
                    line.append([*metrics(r,im),boundary,err[mask].mean()])
                values.append(line)
            if adaptive:
                msg = f"{w}x{h} {name}"
                for label,avg in zip(("Lite","Broadcast","Adaptive"),np.mean(values,axis=0)):
                    msg += " %s %.3f %.5f %.3f %.3f" % (label,*avg)
                print(msg,flush=True)
                continue
            a,b=np.mean(values,axis=0)
            wins=sum(t[1][0]>t[0][0] for t in values)
            print(f"{w}x{h} {name} Lite %.3f %.5f %.3f %.3f Broadcast %.3f %.5f %.3f %.3f wins %d" %
                  (*a,*b,wins),flush=True)
        if w==1440:
            stats=np.array([[native(im) for im in outputs()] for _ in range(28)])
            print("native grid_excess Xgradient",stats.mean(axis=0).tolist())
        assert not f.read(1)


if __name__=="__main__":
    if sys.argv[1]=="prepare" and len(sys.argv)==6:
        prepare(sys.argv[2:])
    elif sys.argv[1] in ("score","adaptive"):
        for w,h in SIZES:
            score(w,h,sys.argv[1]=="adaptive")
    else:
        raise SystemExit("prepare test1.ts ... test4.ts | score | adaptive")
