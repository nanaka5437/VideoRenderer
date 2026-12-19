
#ifdef UNPACK_FLOW
Texture2D<int2> forward4 : register(t0);
Texture2D<int2> backward4 : register(t1);
RWTexture2D<float4> converted : register(u2);
[numthreads(8,8,1)]
void unpackFlow(uint3 id:SV_DispatchThreadID){
 uint w,h; forward4.GetDimensions(w,h);
 if(any(2*id.xy>=uint2(w,h)))return;
 float4 sum=0;
 [unroll] for(uint j=0;j<4;j++){
 uint2 q=min(id.xy*2+uint2(j%2,j/2),uint2(w,h)-1);
 sum+=float4(forward4[q],backward4[q]);
 }
 // S10.5 in pixels, four 4x4 vectors per 8x8 block.
 converted[id.xy]=sum/128.0;
}
#else
// Compile once per entry point (cs_5_0). Coordinates in luma pixels.
Texture2D<float> a : register(t0);
Texture2D<float> b : register(t1);
Texture2D<float4> flow : register(t2); // forward.xy, backward.zw
Texture2D<float2> ca : register(t3);
Texture2D<float2> cb : register(t4);
Texture2D<float> sceneCut : register(t5);
SamplerState linearClamp : register(s0);
RWTexture2D<float> yOut : register(u0);
RWTexture2D<float> second : register(u1);
RWTexture2D<float4> vectors : register(u2);
RWTexture2D<float2> uvOut : register(u3);

[numthreads(16,16,1)]
void down(uint3 id : SV_DispatchThreadID) {
    uint w,h; a.GetDimensions(w,h);
    if(any(id.xy >= (uint2(w,h)+1)/2)) return;
    float2 uv=(2*id.xy+1)/float2(w,h);
    yOut[id.xy]=a.SampleLevel(linearClamp,uv,0);
    second[id.xy]=b.SampleLevel(linearClamp,uv,0);
}

#ifdef TEMPORAL
// Row 0 stores the classification, rows 1..10 store recent mean luma changes.
// A single lane updates the history once per frame pair.
RWTexture2D<float4> historyOut : register(u4);
Texture2D<float4> history : register(t6);
Texture2D<float4> previous : register(t7);

// Column zero is the global history. Regional histories are stacked
// vertically in 11 planes, one texel per 64x64 luma region per plane.
void classify(float change, bool cut, uint2 base, uint stride) {
    int count=cut ? 0 : min(10,1+(int)history[base].w);
    float peak=0;
    float d[10];
    [unroll] for(int i=9;i>=0;--i) {
        float v=0;
        if(i<count) {
            if(i==0) v=change;
            else v=history[base+uint2(0,stride*i)].x;
        }
        d[i]=v;
        historyOut[base+uint2(0,stride*(i+1))]=float4(v,0,0,0);
        peak=max(peak,v);
    }
    // Partial motion or very low contrast may be ambiguous. Require two
    // matching periods for telecine, never assign a rate to a static shot.
    int mask=0;
    float threshold=max(0.24,peak*0.14);
    [unroll] for(int j=0;j<10;j++) if(d[j]>threshold) mask|=1<<j;
    int rate=0, step=0;
    if(count==10 && mask!=0) {
        int cycle=mask&31;
        if(mask==1023) rate=INPUT_RATE;
        else if(mask==341 || mask==682) {
            if(INPUT_RATE==60) rate=30;
            else step=1;
        }
        else if(cycle==(mask>>5) &&
                ((INPUT_RATE==30 && countbits(cycle)==4) ||
                 (INPUT_RATE==60 && (cycle==5 || cycle==10 || cycle==20 || cycle==9 || cycle==18))))
            rate=24;
        else if(countbits(mask)<=6 && (mask&(mask>>1))==0 && countbits(mask)>=2)
            step=1;
    }
    #ifdef REGIONAL
    if(base.x>0) {
        // An isolated change need not be animation. Require repeated
        // exposures at a regular interval before holding the earlier image.
        if(step!=0) {
            step=0;
            [unroll] for(int k=2;k<=5;k++) {
                int valid=(1<<(10-k))-1;
                if((mask&valid)==((mask>>k)&valid) && countbits(mask&((1<<k)-1))==1)
                    step=1;
            }
        }
        bool quiet=count==10 && peak<0.35;
        if(quiet) { rate=-1; step=0; }
        bool weak=(mask&1)==0 && change<1.5;
        float hold=step && !weak ? 1.0 : 0.0;
        float blend=quiet || weak ? 1.0 : 0.0;
        float film=rate>0 && rate<INPUT_RATE ? 1.0 : 0.0;
        // Store continuous weights separately from the discrete labels.
        historyOut[base+uint2(0,stride)]=float4(d[0],blend,hold,film);
        historyOut[base]=float4(rate,step,weak,count);
        return;
    }
#endif
    historyOut[base]=float4(rate,step,(mask&1)==0,count);
}

#ifdef REGIONAL
groupshared float regionDiff[256];
[numthreads(16,16,1)]
void classifyRegion(uint3 group:SV_GroupID,uint3 id:SV_DispatchThreadID,uint i:SV_GroupIndex) {
    // The input is the quarter-resolution pyramid. Do not count padding
    // in partial blocks at the right and bottom edges.
    uint w,h;
    a.GetDimensions(w,h);
    uint2 extent=min(uint2(16,16),uint2(w,h)-group.xy*16);
    regionDiff[i]=all(id.xy<uint2(w,h)) ? abs(a[id.xy]-b[id.xy]) : 0;
    GroupMemoryBarrierWithGroupSync();
    for(uint n=128;n>0;n/=2) {
        if(i<n) regionDiff[i]+=regionDiff[i+n];
        GroupMemoryBarrierWithGroupSync();
    }
    if(i==0) classify(regionDiff[0]*255/(extent.x*extent.y),
        sceneCut[uint2(0,0)]>0.5,group.xy+uint2(1,0),(h+15)/16);
}
#endif

float4 cadenceAt(float2 center) {
#ifdef REGIONAL
    return history[uint2(center/64)+uint2(1,0)];
#else
    return history[uint2(0,0)];
#endif
}

// Advect the previous midpoint to the current block. Reject inconsistent
// changes of direction, low confidence, repetitions and scene boundaries.
float2 stabilize(float2 center,float2 grid,float2 v,float confidence) {
    float4 state=cadenceAt(center);
    float2 pos=center-v;
    if(state.w<2 || state.y!=0 || state.z!=0 ||
       any(pos<0) || any(pos>=8*grid)) return v;
    float4 old=previous.SampleLevel(linearClamp,pos/(8*grid),0);
    float gate=1-smoothstep(0.45,2.5,length(old.xy-v));
    float moving=smoothstep(0.35,1.5,min(length(v),length(old.xy)));
    return lerp(v,old.xy,0.38*gate*moving*min(confidence,old.z));
}
#endif

// Coarse luma change detector. Hold the earlier picture across hard cuts.
groupshared float changes[256];
[numthreads(16,16,1)]
void detect(uint3 id:SV_DispatchThreadID,uint i:SV_GroupIndex) {
    float2 uv=(id.xy+0.5)/16;
    changes[i]=abs(a.SampleLevel(linearClamp,uv,0)-b.SampleLevel(linearClamp,uv,0));
    GroupMemoryBarrierWithGroupSync();
    for(uint n=128;n>0;n/=2) {
        if(i<n) changes[i]+=changes[i+n];
        GroupMemoryBarrierWithGroupSync();
    }
#ifdef TEMPORAL
    if(!i) classify(changes[0]*(255.0/256),changes[0]*255>36*256,uint2(0,0),1);
#endif
    if(!i) yOut[uint2(0,0)]=(changes[0]*255 > 36*256) ? 1.0 : 0.0;
}

groupshared float2 costs[32];
groupshared float4 choices[32];

// Two independent argmins in the same workgroup, deterministic on ties.
void reduce(uint i,uint count) {
    GroupMemoryBarrierWithGroupSync();
    for(uint n=count/2;n>0;n/=2) {
        if(i<n) {
            if(costs[i+n].x<costs[i].x) {
                costs[i].x=costs[i+n].x;
                choices[i].xy=choices[i+n].xy;
            }
            if(costs[i+n].y<costs[i].y) {
                costs[i].y=costs[i+n].y;
                choices[i].zw=choices[i+n].zw;
            }
        }
        GroupMemoryBarrierWithGroupSync();
    }
}

static const int2 cross4[4]={int2(-1,0),int2(1,0),int2(0,-1),int2(0,1)};

[numthreads(32,1,1)]
void search(uint3 block:SV_GroupID,uint i:SV_GroupIndex) {
    uint w,h; a.GetDimensions(w,h);
    float2 inv=1.0/float2(w,h);
    float4 seed=0, v=0;
#ifndef FIRST
    int2 parent=block.xy/2;
    uint pw,ph; flow.GetDimensions(pw,ph);
    seed=2*flow[parent];
    if(i>=26 && i<30)
        v=2*flow[clamp(parent+cross4[i-26],0,int2(pw,ph)-1)];
#endif
    if(i<25) {
        float2 offset=int2(i%5,i/5)-2;
#ifdef FIRST
        offset*=2;
#endif
        v=seed+offset.xyxy;
    }
    // Stratified SAD over each 8x8 block. Always consider zero motion.
    float2 err=0;
    [unroll] for(int k=0;k<16;k++) {
        float2 p=(block.xy*8+uint2(k%4,k/4)*2+1)*inv;
        float refA=a.SampleLevel(linearClamp,p,0);
        float refB=b.SampleLevel(linearClamp,p,0);
        err+=abs(float2(refA-b.SampleLevel(linearClamp,p+v.xy*inv,0),
                        refB-a.SampleLevel(linearClamp,p+v.zw*inv,0)));
    }
    float4 penalty=abs(v-seed)*0.11+abs(v)*0.035;
    costs[i]=err*(255.0/16)+penalty.xz+penalty.yw;
    choices[i]=v;
    reduce(i,32);
    if(i==0) vectors[block.xy]=choices[0];
}

float4 readFlow(float2 p,float2 grid) {
    return flow.SampleLevel(linearClamp,p/(8*grid),0);
}

#ifdef TRACKING
// Each block on B pulls its predecessor from A. Plane 0 stores backward
// displacement, age and a ten-bit update mask (exact in binary16).
// Plane 1 carries the sub-block remainder and filtered backward velocity.
// Plane 2 contains continuous confidence and synthesis weights.
Texture2D<float4> tracks : register(t8);
RWTexture2D<float4> updated : register(u5);

[numthreads(8,8,1)]
void follow(uint3 id:SV_DispatchThreadID) {
    uint w,h,gw,gh;
    a.GetDimensions(w,h); flow.GetDimensions(gw,gh);
    uint2 q=id.xy;
    if(any(q>=uint2(gw,gh))) return;
    uint2 dy=uint2(0,gh);
    float2 size=float2(w,h);
    float2 center=min(q*8+4,size-0.5);
    float2 back=flow[q].zw;
    float2 pos=center+back;
    float2 grid=float2(gw,gh);
    float2 fwd=flow.SampleLevel(linearClamp,pos/(8*grid),0).xy;
    float residual=0,change=0;
    [unroll] for(int i=0;i<16;i++) {
        float2 p=(q*8+uint2(i%4,i/4)*2+1)/size;
        float y=b.SampleLevel(linearClamp,p,0);
        change+=abs(y-a.SampleLevel(linearClamp,p,0));
        residual+=abs(y-a.SampleLevel(linearClamp,p+back/size,0));
    }
    change*=255.0/16;
    residual*=255.0/16;
    float roundTrip=length(fwd+back)/(1+0.04*length(back));
    float certainty=(1-smoothstep(0.6,4,roundTrip))*(1-smoothstep(4,20,residual));
    bool cut=sceneCut[uint2(0,0)]>0.5;
    bool valid=!cut && all(pos>=0) && all(pos<size) && certainty>0.2 && residual<=change+1;

    // Carry fractional motion instead of rounding every interval to a tile.
    int2 nearCell=clamp(int2(floor(pos/8)),int2(0,0),int2(gw,gh)-1);
    float2 drift=tracks[nearCell+int2(dy)].xy;
    float2 travel=back+drift;
    int2 offset=int2(round(travel/8));
    int2 source=int2(q)+offset;
    valid=valid && all(source>=0) && all(source<int2(gw,gh));
    source=clamp(source,int2(0,0),int2(gw,gh)-1);
    float4 old=tracks[source];
    float2 prior=tracks[source+int2(dy)].zw;
    valid=valid && old.z>0;
    float2 remainder=valid ? travel-8*offset : 0;
    float2 velocity=back;
    if(valid && dot(back,prior)>0)
        velocity=lerp(back,prior,0.35*certainty*(1-smoothstep(0.5,3,length(prior-back))));

    int age=cut ? 0 : (valid ? min(10,1+(int)old.z) : 1);
    bool changed=change>max(0.85,1.4*residual) || change>5;
    int bits=cut ? 0 : (((valid ? (int)old.w : 0)<<1)&1023) | (changed?1:0);
    bool step=false,film=false;
    if(age==10 && bits!=0 && bits!=1023) {
        int cycle=bits&31;
        film=(INPUT_RATE==60 && (bits==341 || bits==682)) ||
             (cycle==(bits>>5) && ((INPUT_RATE==30 && countbits(cycle)==4) ||
              (INPUT_RATE==60 && (cycle==5 || cycle==10 || cycle==20 || cycle==9 || cycle==18))));
        [unroll] for(int k=2;k<=5;k++) {
            int low=(1<<(10-k))-1;
            if(!film && (bits&low)==((bits>>k)&low) && countbits(bits&((1<<k)-1))==1)
                step=true;
        }
    }
    float weight=valid ? certainty*saturate((age-1)/4.0) : 0;
    float damp=(!changed && change<1.5) ? weight : 0;
    updated[q]=float4(back,age,bits);
    updated[q+dy]=float4(remainder,velocity);
    updated[q+2*dy]=float4(weight,step && changed ? weight : 0,film ? weight : 0,damp);
}

float4 tracked(float2 p,float2 grid,float plane) {
    float2 t=clamp(p/8,0.5,grid-0.5);
    return tracks.SampleLevel(linearClamp,(t+float2(0,plane*grid.y))/(grid*float2(1,3)),0);
}
#endif

// Re-anchor endpoint motion on the missing time slice. Evaluate symmetric
// forward/backward warps against each other before interpolating the field.
[numthreads(16,1,1)]
void midpoint(uint3 block:SV_GroupID,uint i:SV_GroupIndex) {
    uint w,h,gw,gh;
    a.GetDimensions(w,h);flow.GetDimensions(gw,gh);
    float2 inv=1.0/float2(w,h),grid=float2(gw,gh);
    float2 center=block.xy*8+4;
    float4 v=flow[block.xy];
    float2 f=readFlow(center-0.5*v.xy,grid).xy;
    float2 r=-readFlow(center-0.5*v.zw,grid).zw;
    float2 seed=(f+r)*0.5;
    float2 d=0;
    if(i<9) d=round(seed)+(int2(i%3,i/3)-1);
    if(i==9) d=f;
    if(i==10) d=r;
    if(i==11) d=v.xy;
    if(i==12) d=-v.zw;
    if(i==13) d=seed;
    if(i==14) d=(v.xy-v.zw)*0.5;
    float err=0;
    [unroll] for(int k=0;k<16;k++) {
        float2 p=block.xy*8+uint2(k%4,k/4)*2+1;
        err+=abs(a.SampleLevel(linearClamp,(p-0.5*d)*inv,0)
                -b.SampleLevel(linearClamp,(p+0.5*d)*inv,0));
    }
    costs[i]=err*(255.0/16)+0.09*length(d-seed)+0.03*length(d);
    choices[i]=d.xyxy;
    reduce(i,16);
#ifdef ADAPTIVE
    // Lane 15 evaluates zero motion. Its cost survives the reduction.
    if(i==0) {
        float2 best=choices[0].xy;
        float2 left=center-0.5*best, right=center+0.5*best;
        float2 forward=readFlow(left,grid).xy;
        float2 reverse=readFlow(right,grid).zw;
        float mismatch=max(length(forward-best),length(reverse+best));

        float residual=max(0,costs[0].x-0.09*length(best-seed)-0.03*length(best));
        float still=max(0,costs[15].x-0.09*length(seed));
        float gain=saturate((still-residual)/(still+0.25));
#ifdef ADAPTIVE_STRONG
        float consistency=1-smoothstep(0.6,4.0,mismatch/(1+0.04*length(best)));
        float support=smoothstep(0.08,0.70,gain);
        float match=1-smoothstep(2,14,residual);
        float confidence=support*match*lerp(0.18,1.0,consistency);
#else
        float consistency=1-smoothstep(1.0,5.0,mismatch/(1+0.04*length(best)));
        float support=smoothstep(0.03,0.45,gain);
        float match=1-smoothstep(4,20,residual);
        // A clear reduction of the block error can compensate for a noisy vector.
        float confidence=match*lerp(0.15,1.0,0.55*consistency+0.45*support);
        confidence=max(confidence,smoothstep(0.55,0.9,gain));
#endif
        // Lower confidence near picture boundaries.
        if(any(min(left,right)<0)||any(max(left,right)>=float2(w,h))) confidence=0;
#ifdef TEMPORAL
        best=stabilize(center,grid,best,confidence);
#ifdef TRACKING
        float2 target=center+0.5*best;
        float2 filtered=-tracked(target,grid,1).zw;
        float agree=1-smoothstep(0.3,2.0,length(filtered-best));
        float evidence=tracked(target,grid,2).x;
        if(dot(best,filtered)>0)
            best=lerp(best,filtered,0.45*evidence*agree*confidence);
#endif
        if(cadenceAt(center).z>0) confidence=0;
#endif
        vectors[block.xy]=float4(best,confidence,length(best));
    }
#else
    if(i==0) vectors[block.xy]=float4(choices[0].xy,costs[0].x,length(f-r));
#endif
}

[numthreads(16,16,1)]
void synth(uint3 id:SV_DispatchThreadID) {
    uint w,h,gw,gh;
    a.GetDimensions(w,h);flow.GetDimensions(gw,gh);
    if(id.x>=w||id.y>=h)return;
    float2 inv=1.0/float2(w,h);
    if(sceneCut[uint2(0,0)]>0.5) {
        yOut[id.xy]=a[id.xy];
        if(((id.x|id.y)&1)==0) uvOut[id.xy/2]=ca[id.xy/2];
        return;
    }
    float2 p=id.xy+0.5;
    float4 m=readFlow(p,float2(gw,gh));
    float2 delta=m.xy*0.5;
    float2 sa=(p-delta)*inv,sb=(p+delta)*inv;
    float va=a.SampleLevel(linearClamp,sa,0),vb=b.SampleLevel(linearClamp,sb,0);
    float origA=a[id.xy],origB=b[id.xy];
    // Avoid moving stationary detail and reduce errors near occlusions.
    float risk=255*(abs(va-vb)-abs(origA-origB));
    float trust=1-smoothstep(3,28,risk);
#ifdef ADAPTIVE
    // Interpolating opposing vectors can create a false stationary region.
    float cancellation=max(0,m.w-length(m.xy));
#ifdef ADAPTIVE_STRONG
    float local=1-smoothstep(0.5,4,cancellation);
    float agreement=1-smoothstep(4,30,255*abs(va-vb));
    trust*=m.z*local*agreement;
#else
    float local=1-smoothstep(1,6,cancellation);
    float agreement=1-smoothstep(10,48,255*abs(va-vb));
    // Retain cleanly aligned moving edges and protect static overlays.
    float edge=smoothstep(8,38,255*abs(origA-origB))*agreement;
    float confidence=lerp(m.z,1,edge);
    trust*=confidence*local*lerp(0.45,1.0,agreement);
#endif
#else
    trust*=1-0.8*smoothstep(12,45,m.z)*smoothstep(2,12,m.w);
#endif
#ifdef TEMPORAL

#ifdef REGIONAL
    // Sample the policy around region centers. Clamp to the second plane
    // so bilinear filtering cannot pick up global or older history.
    float2 tiles=(uint2(w,h)+63)/64;
    float2 q=clamp(p/64,0.5,tiles-0.5);
    float3 policy=history.SampleLevel(linearClamp,
        (q+float2(1,tiles.y))/float2(tiles.x+1,11*tiles.y),0).yzw;
#ifdef TRACKING
    // Follow the point on B corresponding to the midpoint. Ambiguous
    // tracks retain the fixed region policy rather than crossing edges.
    float4 influence=tracked(p+delta,float2(gw,gh),2);
    policy=max(policy,influence.wyz);
#endif
    float hold=policy.y;
    trust*=(1-policy.x)*lerp(1,lerp(0.18,0.85,m.z),policy.z);
#else
    float4 state=history[uint2(0,0)];
    // Keep exposure changes discrete for low-cadence animation. At
    // telecine rates soften interpolation only in ambiguous regions.
    if(state.y>0 && state.z==0) {
        yOut[id.xy]=origA;
        if(((id.x|id.y)&1)==0) uvOut[id.xy/2]=ca[id.xy/2];
        return;
    }
    if(state.z>0) trust=0;
    else if(state.x>0 && state.x<INPUT_RATE) trust*=lerp(0.25,1.0,m.z);
#endif
#endif
    float y=lerp((origA+origB)*0.5,(va+vb)*0.5,trust);
#ifdef REGIONAL
    y=lerp(y,origA,hold);
#endif
    yOut[id.xy]=y;
    if(((id.x|id.y)&1)==0) {
        float2 uv=(id.xy+1)*inv;
        float2 cc=(ca.SampleLevel(linearClamp,uv-delta*inv,0)+cb.SampleLevel(linearClamp,uv+delta*inv,0))*0.5;
        float2 chroma=lerp((ca[id.xy/2]+cb[id.xy/2])*0.5,cc,trust);
#ifdef REGIONAL
        chroma=lerp(chroma,ca[id.xy/2],hold);
#endif
        uvOut[id.xy/2]=chroma;
    }
}

[numthreads(16,16,1)]
void packLuma(uint3 id:SV_DispatchThreadID){
 uint w,h; a.GetDimensions(w,h);
 if(any(id.xy>=uint2(w,h)))return;
 yOut[id.xy]=a[id.xy];
 second[id.xy]=b[id.xy];
}
#endif
