#pragma once
#include <d3d11.h>

// Device-bound resources. The original video stays on the GPU.
class CCnnUpscaler {
    CComPtr<ID3D11ComputeShader> m_compute;
    CComPtr<ID3D11PixelShader> m_combine;
    CComPtr<ID3D11SamplerState> m_linear;
    CComPtr<ID3D11Buffer> m_params[2];
    CComPtr<ID3D11ShaderResourceView> m_result;
    CComPtr<ID3D11UnorderedAccessView> m_output;
    UINT m_width = 0, m_height = 0;
    int m_model = -1;
    HRESULT m_status = S_FALSE;

    HRESULT Init(ID3D11Device* device, int model);
    HRESULT Allocate(ID3D11Device* device, UINT width, UINT height);

public:
    void Reset();
    HRESULT Bind(ID3D11Device* device, ID3D11DeviceContext* ctx, int model,
                 ID3D11ShaderResourceView* input, UINT width, UINT height);
    ID3D11PixelShader* Combine() const { return m_combine; }
    void Unbind(ID3D11DeviceContext* ctx);
};
