"""Score displayed DIB files made with play.exe on the test TS files."""
import numpy as np
from scipy.ndimage import gaussian_filter
import sys
import struct


def capture(name):
    with open(name, "rb") as f:
        size, w, h, _, bits = struct.unpack("<IiiHH", f.read(16))
        assert bits == 32 and size==40
        f.seek(size)
        a = np.fromfile(f, dtype=np.uint8).reshape(abs(h), w, 4)
    return a[::-1] if h>0 else a


def luma(im):
    return im[:,:,2]*np.float32(.2126)+im[:,:,1]*np.float32(.7152)+im[:,:,0]*np.float32(.0722)


def scores(x, y):
    def blur(a):
        return gaussian_filter(a, 1.5, radius=5)
    u,v = blur(x),blur(y)
    c1,c2 = 2.55**2,7.65**2
    ssim=((2*u*v+c1)*(2*(blur(x*y)-u*v)+c2)/
          ((u*u+v*v+c1)*(blur(x*x)-u*u+blur(y*y)-v*v+c2)))
    return 10*np.log10(255**2/np.mean((x-y)**2)),ssim[5:-5,5:-5].mean()


def native(y, iw):
    values=[]
    for plane,n in ((y,iw),(y.T,1080)):
        diff=np.abs(np.diff(plane,axis=1))
        def avg(p):
            return diff[:,np.rint(p*plane.shape[1]/n).astype(int)-1].mean()
        grid = np.arange(8,n-4,8)
        values.append(avg(grid)-avg(grid+4))
    return np.mean(values),np.abs(np.diff(y,axis=1)).mean()


if __name__=="__main__":
    for name in sys.argv[1:]:
        ref=None
        if name.startswith("chart"):
            ref=(np.fromfile("playref.y",dtype="u1").reshape(1080,1920).astype("f")-16)*255/219
        for mode in (2,6,7,8):
            y=luma(capture(f"{name}{mode}.dib"))
            assert y.std()>2
            a,b=scores(ref,y) if ref is not None else native(y,1920 if name=="full" else 1440)
            print(name,mode,"%.5f %.5f"%(a,b))
