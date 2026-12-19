"""Summarize --sequence trials, frame error and cadence diagnostics."""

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
    scores=read('regional-scores.csv')
    clips=['news','music','animeA','information','animeB','rally']
    trials=[]
    overview=[]
    detail=[]
    for method in ('temporal','regional'):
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
                psnr_without_rally=stats([r for r in group if r['clip']!='5'])['psnr'],
                gpu3d=med('gpu3d'),misses=sum(int(r['misses']) for r in perfrows),**stats(group)))
    write('regional-trials.csv',trials)
    write('regional-overview.csv',overview)
    write('regional-clips.csv',detail)
    cadence=[]
    for hz,path in [(30,'regional.bin'),(60,'regional-native.bin')]:
        frames=3*hz
        trace=np.fromfile(path,'<f4').reshape(-1,4)
        for i,t in enumerate(trace[-6*frames*17*24:].reshape(6,frames,17,24,4)):
            # Skip the global column and include partial tiles as individual units.
            speed,step,weak,count=t[:,:,1:,:].transpose(3,0,1,2)
            assert not np.any((speed!=0)&(step>0))
            masks=[speed==v for v in (24,30,60,-1)]+[step>0,(speed==0)&(step==0)]
            shares=[m.mean() for m in masks]
            # Mixed if two moving classes each account for >=5% of the grid.
            mixed=(np.stack([m.mean((1,2))>=.05 for m in masks[:3]+[masks[4]]]).sum(0)>=2)
            row=dict(input_rate=hz,clip=clips[i],frames=frames,mixed=int(mixed.sum()))
            for key,v in zip(('fps24','fps30','fps60','static','stepped','unknown'),shares):
                row[key]=v
            assert abs(sum(shares)-1)<1.e-6
            cadence.append(row)
    write('regional-cadence.csv',cadence)

if __name__=='__main__':
    main()
