"""Paired quality, timings and motion history retention on 8x8 blocks."""
import numpy as np
from sequence_summary import read, write, stats
from statistics import median
from prepare import SIZES

def main():
    scores=read('tracked-scores.csv')
    clips=['news','music','animeA','information','animeB','rally']
    paired=read('tracked-paired.csv')
    trials=[]
    overview=[]
    detail=[]
    for method in ('regional','tracked'):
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
            gpu=[[float(x['gpu_ms_per_pair']) for x in paired if int(x['width'])==w and x['method']==m]
                 for m in ('regional','tracked')]
            assert all(len(x)==12 for x in gpu)
            overview.append(dict(width=w,height=h,method=method,gpu_ms=median(gpu[int(method=="tracked")]),
                gpu_ratio=median(b/a for a,b in zip(*gpu)) if method=="tracked" else 1,
                ms=med('median'),p95=med('p95'),
                psnr_without_rally=stats([r for r in group if r['clip']!='5'])['psnr'],
                gpu3d=med('gpu3d'),misses=sum(int(r['misses']) for r in perfrows),**stats(group)))
    write('tracked-trials.csv',trials)
    write('tracked-overview.csv',overview)
    write('tracked-clips.csv',detail)

    audit=[]
    for hz,path in [(30,'tracked.bin'),(60,'tracked-native.bin')]:
        n=3*hz
        frames=np.memmap(path,mode='r',dtype='<f2').reshape(-1,4)
        data=frames[-6*n*135*180:].reshape(6,n,135,180,4)
        for name,t in zip(clips,data):
            moving=np.any(t[:,:,:,:2]!=0,axis=-1)
            age=t[:,:,:,2]
            valid=moving & (age>0)
            assert np.all((age>=0)&(age<=10))
            audit.append(dict(input_rate=hz,clip=name,blocks=age.size,
                moving=int(valid.sum()),retained=int((valid&(age>=2)).sum()),
                full_window=int((valid&(age==10)).sum()),
                restarted=int((valid&(age==1)).sum()),cut=int((age==0).sum())))
    write('tracked-retention.csv',audit)

if __name__=='__main__':
    main()
