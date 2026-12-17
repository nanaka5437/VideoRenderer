// Standalone D3D11 H.264 VLD external-reference test.
#include "H264Probe.h"
constexpr UINT W = 256, H = 256;
Bytes slice(int a, int b, int bias, int dx)
{
    Bits s;
    s.ue(0);
    s.ue(1);
    s.ue(0); // first MB, B, PPS 0
    s.put(4, 2);
    s.put(4, 2); // frame_num, POC between 0 and 4
    s.put(1, 1);
    s.put(3, 0); // spatial direct, default counts and lists
    s.ue(4);
    s.ue(0); // luma/chroma denominators
    for (int weight : {a, b})
    {
        s.put(1, 1);
        s.se(weight);
        s.se(bias);
        s.put(1, 0);
    }
    s.se(0);
    s.ue(1); // QP delta, disable deblocking
    for (UINT i = 0; i < W * H / 256; ++i)
    {
        s.ue(0);
        s.ue(3); // no skip, B_Bi_16x16
        s.se(0);
        s.se(0);
        s.se(i == 0 ? dx * 4 : 0);
        s.se(0); // Subsequent MBs predict the same MV.
        s.ue(0); // no residual
    }
    s.put(1, 1);
    Bytes out{0, 0, 1, 1}; // non-reference slice
    unsigned zeros = 0;
    for (BYTE v : s.data)
    {
        if (zeros >= 2 && v <= 3)
        {
            out.push_back(3);
            zeros = 0;
        }
        out.push_back(v);
        zeros = v ? 0 : zeros + 1;
    }
    out.resize((out.size() + 127) & ~size_t(127));
    return out;
}

int main(int argc, char **argv)
try
{

    H264Probe gpu(W, H, 3);
    auto &dev = gpu.dev;
    auto &ctx = gpu.ctx;
    auto &pool = gpu.pool;
    ComPtr<ID3D11Texture2D> external[2], readback;
    D3D11_TEXTURE2D_DESC td{};
    pool->GetDesc(&td);
    td.ArraySize = 1;
    td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    for (auto &t : external)
        CHECK(dev->CreateTexture2D(&td, nullptr, &t));
    td.BindFlags = 0;
    td.Usage = D3D11_USAGE_STAGING;
    td.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    CHECK(dev->CreateTexture2D(&td, nullptr, &readback));

    bool ok = true;
    struct Case
    {
        int da, db, a, b, bias, dx;
    };
    const Case cases[] = {{0, 0, 24, 8, 0},
                          {61, 0, 24, 8, 0},
                          {61, 97, 24, 8, 0},
                          {61, 97, 32, -32, 13},
                          {61, 97, 16, 16, 0, 1}};
    bool cold = argc > 1 && !strcmp(argv[1], "--cold");
    bool stress = argc > 1 && !strcmp(argv[1], "--stress");
    if (argc > 1 && !cold && !stress)
    {
        puts("probe [--cold|--stress]");
        return 2;
    }
    const int total = stress ? 100 : int(std::size(cases));
    printf("init=%s B frames=%d sync=event\n", cold ? "none" : "IDR+I", total);

    for (int step = cold ? 0 : -2; step < total; ++step)
    {
        auto c = cases[std::max(0, step) % std::size(cases)];
        if (stress && step >= 0)
        {
            c.da += 17 * step;
            c.db += 29 * step;
        }
        Bytes src[2] = {Bytes(W * H * 3 / 2, 128), Bytes(W * H * 3 / 2, 128)};
        for (UINT i = 0; i < W * H; ++i)
        {
            src[0][i] = BYTE(i % W + 3 * (i / W) + c.da);
            src[1][i] = BYTE(7 * (i % W) + 11 * (i / W) + c.db);
        }
        for (UINT k = 0; step >= 0 && k < 2; ++k)
        {
            ctx->UpdateSubresource(external[k].Get(), 0, nullptr, src[k].data(), W, 0);
            ctx->CopySubresourceRegion(pool.Get(), k, 0, 0, 0, external[k].Get(), 0, nullptr);
        }
        // Finish GPU copies before handing the surfaces to the video engine.
        if (step >= 0)
        {
            gpu.waitGPU();
        }
        auto bs = step < 0 ? gpu.prime(step + 2) : slice(c.a, c.b, c.bias, c.dx);
        BYTE target = BYTE(step < 0 ? step + 2 : 2);
        gpu.submit(step, target, bs);
        ctx->CopySubresourceRegion(readback.Get(), 0, 0, 0, 0, pool.Get(), target, nullptr);
        D3D11_MAPPED_SUBRESOURCE map{};
        CHECK(ctx->Map(readback.Get(), 0, D3D11_MAP_READ, 0, &map));
        int errors = 0, worst = 0;
        for (UINT i = 0; i < W * H; ++i)
        {
            int expected = std::clamp(
                ((c.a * src[0][i] + c.b * src[1][i + (i % W < W - 1 ? c.dx : 0)] + 16) >> 5) + c.bias, 0,
                255);
            if (step < 0)
                expected = 128;
            int got = static_cast<BYTE *>(map.pData)[(i / W) * map.RowPitch + i % W];
            if (got != expected)
            {
                if (!errors)
                    printf("first mismatch %u: %d vs expected %d\n", i, got, expected);
                ++errors;
                worst = std::max(worst, abs(got - expected));
            }
        }
        ctx->Unmap(readback.Get(), 0);
        if (step < 0)
            printf("Init surface %d Y=128 errors=%d/%u\n", step + 2, errors, W * H);
        else if (!stress || errors)
            printf("A+%d B+%d w=(%d,%d) bias=%d dx=%d Y errors=%d/%u max=%d\n", c.da, c.db, c.a, c.b, c.bias,
                   c.dx, errors, W * H, worst);
        ok &= !errors;
    }
    printf("B luma samples checked: %u\n", total * W * H);
    puts(ok ? "PASS" : "FAIL");
    return ok ? 0 : 1;
}
catch (HRESULT hr)
{
    printf("Aborted: %08lX\n", hr);
    return 2;
}
