"""Compare the missing middle image with hold, temporal averaging and GPU MEMC."""
import csv
import json
from pathlib import Path
import numpy as np
from prepare import SIZES


def planes(w,h):
    def load(suffix):
        return np.memmap(f"{w}.{suffix}",mode="r",dtype="u1").reshape(-1,h*3//2,w)
    pairs=load("pair")
    return pairs[::2],pairs[1::2],load("ref"),load("mid")


def score(pred,truth,h):
    a=pred[:h].astype("f")
    b=truth[:h].astype("f")
    def block(x):
        return x[:h//8*8].reshape(h//8,8,-1,8).mean((1,3))
    ma,mb=block(a),block(b)
    va=block(a*a)-ma*ma
    vb=block(b*b)-mb*mb
    cov=block(a*b)-ma*mb
    ssim=((2*ma*mb+2.55**2)*(2*cov+7.65**2)/((ma*ma+mb*mb+2.55**2)*(va+vb+7.65**2))).mean()
    mse=np.mean((a-b)**2,dtype='d')
    return [mse,ssim,np.abs(a-b).mean(),np.abs(pred[h:].astype('f')-truth[h:]).mean()]


def db(mse):
    return 10*np.log10(255**2/max(mse,1e-12))


def evaluate():
    meta=json.loads(Path('clips.json').read_text())
    with open('scores.csv','w',newline='') as out,open('quality.csv','w',newline='') as summary:
        writer=csv.writer(out)
        writer.writerow("width,height,clip,fraction,step,index,method,mse,ssim,mae,uv_mae".split(','))
        sw=csv.writer(summary)
        sw.writerow("width,height,step,method,pooled_psnr,ssim,mae,uv_mae,wins,n,frame_psnr,noncut_pooled_psnr,noncut_ssim,noncut_n".split(','))
        for w,h in SIZES:
            a,b,ref,mid=planes(w,h)
            assert len(a)==len(b)==len(ref)==len(mid)==len(meta)*2
            scores=[]
            cuts=[]
            methods=['hold','blend','memc']
            for i,r in enumerate(ref):
                blend=((a[i].astype('u2')+b[i]+1)//2).astype('u1')
                scores.append([])
                cuts.append(np.abs(a[i,:h].astype("f")-b[i,:h]).mean()>36)
                for name,img in zip(methods,[a[i],blend,mid[i]]):
                    values=score(img,r,h)
                    scores[-1].append(values)
                    writer.writerow([w,h,*meta[i//2][:2],1+i%2,i,name,*values])
            for step in (1,2,0):
                subset=np.array(scores)[step-1::2] if step else np.array(scores)
                mask=np.array(cuts)[step-1::2] if step else np.array(cuts)
                for j,name in enumerate(methods):
                    m,ss,mae,uv=subset[:,j].mean(0)
                    sw.writerow([w,h,step,name,db(m),ss,mae,uv,int((subset[:,j,0]<subset[:,1,0]).sum()),len(subset),
                                 np.mean([db(e) for e in subset[:,j,0]]),
                                 db(subset[~mask,j,0].mean()) if not mask.all() else "",
                                 subset[~mask,j,1].mean() if not mask.all() else "",int((~mask).sum())])
                vals=subset[:,:,0]
                print(w,step,[round(float(db(m)),3) for m in vals.mean(0)],(vals[:,2]<vals[:,1]).sum(),flush=True)
            summary.flush()
            out.flush()


if __name__=='__main__':
    evaluate()
