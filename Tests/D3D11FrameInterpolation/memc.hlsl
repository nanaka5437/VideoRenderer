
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
    if(i==0) vectors[block.xy]=float4(choices[0].xy,costs[0].x,length(f-r));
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
    trust*=1-0.8*smoothstep(12,45,m.z)*smoothstep(2,12,m.w);
    yOut[id.xy]=lerp((origA+origB)*0.5,(va+vb)*0.5,trust);
    if(((id.x|id.y)&1)==0) {
        float2 uv=(id.xy+1)*inv;
        float2 cc=(ca.SampleLevel(linearClamp,uv-delta*inv,0)+cb.SampleLevel(linearClamp,uv+delta*inv,0))*0.5;
        uvOut[id.xy/2]=lerp((ca[id.xy/2]+cb[id.xy/2])*0.5,cc,trust);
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
