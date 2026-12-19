"""Summarize --sequence trials, frame error and cadence diagnostics."""
from pathlib import Path
import csv
from statistics import median, mean
from math import log10
import numpy as np
from prepare import SIZES

def read(path):
    with open(path) as f:
        return list(csv.DictReader(f))

def write(name,rows):
    with open(name,'w',newline='') as f:
        out=csv.DictWriter(f,fieldnames=rows[0].keys())
        out.writeheader()
        out.writerows(rows)

def stats(rows):
    def avg(field):
        return mean(float(r[field]) for r in rows if r[field])
    return dict(n=len(rows),psnr=10*log10(65025/max(avg('mse'),1.e-12)),
                ssim=avg('ssim'),mae=avg('mae'),delta_mae=avg('delta_mae'))

def main():
    scores=read('sequence-scores.csv')
    clips=['news','music','animeA','information','animeB','rally']
    trials=[]
    overview=[]
    detail=[]
    for method in ('adaptive','temporal'):
        perf=read(method+'.csv')
        trials.extend(dict(method=method,**r) for r in perf)
        for w,h in SIZES+[(0,0)]:
            key=str(w) if w else 'long'
            group=[r for r in scores if r['key']==key and r['method']==method]
            assert len(group)==(180 if w else 540)
            for i,title in enumerate(clips):
                rows=[r for r in group if int(r['clip'])==i]
                detail.append(dict(key=key,clip=title,method=method,**stats(rows)))
            if not w:continue
            perfrows=[r for r in perf if int(r['width'])==w]
            assert len(perfrows)==3
            def med(field):
                return median(float(r[field]) for r in perfrows)
            overview.append(dict(width=w,height=h,method=method,ms=med('median'),p95=med('p95'),
                gpu3d=med('gpu3d'),misses=sum(int(r['misses']) for r in perfrows),**stats(group)))
    write('trials.csv',trials)
    write('overview.csv',overview)
    write('clips.csv',detail)
    cadence=[]
    for rate,source in [(60,'native'),(30,'temporal')]:
        trace=np.fromfile(source+'.bin','<f4').reshape(-1,4)
        assert len(trace)==(1080 if rate==60 else 1800)
        for i,frames in enumerate(trace[-6*(rate*3):].reshape(6,-1,4)):
            speed,steps,repeat,count=frames.T
            cadence.append(dict(input_rate=rate,clip=clips[i],n=len(frames),
                fps24=int(sum(speed==24)),fps30=int(sum(speed==30)),fps60=int(sum(speed==60)),
                stepped=int(sum(steps)),unknown=int(sum((speed==0)&(steps==0))),
                repeat=int(sum((repeat>0)&(count>0))),cut=int(sum(count==0))))
    write('cadence.csv',cadence)

if __name__=='__main__':
    main()
