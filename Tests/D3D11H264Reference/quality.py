"""Evaluate the actual D3D11 outputs, on four held-out Windows ThemeD images."""
import sys
import numpy as np
from PIL import ImageOps, Image
from scipy.ndimage import gaussian_filter
from train import image, degrade

sizes = [(720,480),(960,540),(1280,720),(1440,1080),(1920,1080),(2560,1440)]
sigmas = (0.85, 0.5)


def metrics(ref, out):
    x,y = ref.astype(np.float32),out.astype(np.float32)
    psnr = 10*np.log10(255**2 / np.mean((x-y)**2,dtype=np.float64))
    def blur(a):
        return gaussian_filter(a,1.5,radius=5)
    u,v = blur(x),blur(y)
    c1,c2 = 2.55**2,7.65**2
    ssim = ((2*u*v+c1)*(2*(blur(x*y)-u*v)+c2) /
            ((u*u+v*v+c1)*(blur(x*x)-u*u+blur(y*y)-v*v+c2)))
    return psnr, ssim[5:-5,5:-5].mean(dtype=np.float64)


def main(prepare):
    for w,h in sizes:
        stem = f"q{w}"
        with open(stem + (".lr" if prepare else ".sr"), "wb" if prepare else "rb") as f:
            for sigma in sigmas:
                scores = []
                for i in range(32,36):
                    ref = np.array(ImageOps.fit(image(i), (2*w,2*h), method=Image.Resampling.LANCZOS))
                    if prepare:
                        degrade(ref,sigma).tofile(f)
                        continue
                    pair = np.fromfile(f,dtype=np.uint8,count=8*w*h).reshape(2,2*h,2*w)
                    scores.append([metrics(ref,est) for est in pair])
                if not prepare:
                    mean = np.mean(scores,axis=0)
                    wins = np.sum(np.array(scores)[:,1,0]>np.array(scores)[:,0,0])
                    print(f"{w}x{h} sigma={sigma} 6tap %.3f %.5f CNN %.3f %.5f PSNRwins=%d/4" %
                          (*mean.flatten(),wins),flush=True)
            if not prepare:
                assert f.read(1)==b""


if __name__ == "__main__":
    if sys.argv[1:] not in (["prepare"],["score"]):
        raise SystemExit("quality.py prepare|score")
    main(sys.argv[1]=="prepare")
