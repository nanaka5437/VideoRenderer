// SDR RGB after conversion and deinterlacing. Models were trained on studio-range Y.
Texture2D<float4> src : register(t0);
RWTexture2D<float> luma : register(u0);
float videoY(int2 p) {
    return round(16.0 + 219.0 * saturate(dot(src[p].rgb, float3(0.2126, 0.7152, 0.0722))));
}

#ifdef BROADCAST
#define KERNEL 7
#define ACOUNT 32
#define BCOUNT 24
#else
#define KERNEL 5
#define ACOUNT 16
#define BCOUNT 12
#endif
#define PATCH (KERNEL*KERNEL)
#define BIAS1 (PATCH*ACOUNT)
#define W2 (BIAS1+ACOUNT)
#define BIAS2 (W2+ACOUNT*BCOUNT)
#define W3 (BIAS2+BCOUNT)
#define BIAS3 (W3+4*BCOUNT)
cbuffer Model : register(b0) {float4 params[BIAS3/4+1];}
float coeff(uint i) {return params[i/4][i%4];}
#ifdef ADAPTIVE
cbuffer Correction : register(b1) {float4 extra[253];}
float aw(int i){return extra[i/4][i%4];}
float4 adjust(float patch[25], int x, int y) {
    float p[29];
    [unroll] for(int i=0;i<25;i++)p[i]=patch[i];
    float4 delta;
    float noise=0, gx=0, gy=0, bend=0;
    [unroll] for(int r=0;r<4;r++)
        [unroll] for(int c=0;c<4;c++){
            int i=5*r+c;
            noise+=abs(p[i]-p[i+1]-p[i+5]+p[i+6]);
        }
    [unroll] for(int j=0;j<5;j++){
        gx+=p[5*j+4]-p[5*j];
        gy+=p[20+j]-p[j];
        [unroll] for(int t=0;t<3;t++){
            int u=5*j+t,v=5*t+j;
            bend+=abs(p[u]-2*p[u+1]+p[u+2])+abs(p[v]-2*p[v+5]+p[v+10]);
        }
    }
    p[25]=noise/16;
    p[26]=(abs(gx)+abs(gy))/20;
    p[27]=bend/15;
    p[28]=(((x+1)&7)<2 || ((y+1)&7)<2)?1.0f:0.0f;
    float z=aw(1008);
    [unroll] for(int g=0;g<4;g++)z+=aw(1004+g)*p[25+g];
    float gain=1/(1+exp(-z));
    float h1[20],h2[16];
    [unroll] for(int a=0;a<20;a++){
        float acc=aw(580+a);
        [unroll] for(int k=0;k<29;k++)acc+=aw(29*a+k)*p[k];
        h1[a]=max(0.0f,acc);
    }
    [unroll] for(int b=0;b<16;b++){
        float acc=aw(920+b);
        [unroll] for(int k=0;k<20;k++)acc+=aw(600+20*b+k)*h1[k];
        h2[b]=max(0.0f,acc);
    }
    [unroll] for(int n=0;n<4;n++){
        float acc=aw(1000+n);
        [unroll] for(int k=0;k<16;k++)acc+=aw(936+16*n+k)*h2[k];
        delta[n]=gain*acc;
    }
    return delta;
}
#endif
float4 predict(int2 pos,int2 size) {
    float center=videoY(pos);
    float patch[PATCH];
    [unroll] for(int i=0;i<PATCH;i++){
        int2 q=clamp(pos+int2(i%KERNEL,i/KERNEL)-KERNEL/2,0,size-1);
        patch[i]=(videoY(q)-center)/32.0;
    }
    float a[ACOUNT];
    [unroll] for(int j=0;j<ACOUNT;j++){
        float sum=coeff(BIAS1+j);
        [unroll] for(int k=0;k<PATCH;k++)sum+=coeff(PATCH*j+k)*patch[k];
        a[j]=max(0.0,sum);
    }
    float b[BCOUNT];
    [unroll] for(int l=0;l<BCOUNT;l++){
        float sum=coeff(BIAS2+l);
        [unroll] for(int m=0;m<ACOUNT;m++)sum+=coeff(W2+l*ACOUNT+m)*a[m];
        b[l]=max(0.0,sum);
    }
    float4 residual=params[BIAS3/4];
    [unroll] for(int n=0;n<4;n++)
        [unroll] for(int r=0;r<BCOUNT;r++)residual[n]+=coeff(W3+n*BCOUNT+r)*b[r];
#ifdef ADAPTIVE
    residual+=adjust(patch,pos.x,pos.y);
#endif
    return saturate((center+32.0*residual)/255.0);
}

[numthreads(16,16,1)]
void main(uint3 id : SV_DispatchThreadID) {
    uint w,h;
    src.GetDimensions(w,h);
    if (id.x >= w || id.y >= h) return;
    float4 y = (predict(id.xy, int2(w,h))*255.0 - 16.0)/219.0;
    uint2 p = 2*id.xy;
    luma[p] = y.x;
    luma[p+uint2(1,0)] = y.y;
    luma[p+uint2(0,1)] = y.z;
    luma[p+1] = y.w;
}
