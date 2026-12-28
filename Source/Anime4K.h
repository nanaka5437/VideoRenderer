#pragma once

#include "DX11Helper.h"

// Anime4K by bloc97, networks of size M for SDR pictures of animation. Requires feature level 11_0.
class CAnime4K
{
public:
	enum Network {
		Restore,        // same size, repairs blurred lines
		RestoreSoft,    // same size, repairs aliasing and ringing
		Upscale,        // twice the size, only for results of the others
		UpscaleDenoise, // twice the size
		NETWORKS
	};

private:
	enum { LAYERS = 7 };
	enum { CS_First, CS_Middle, CS_Restore, CS_Upscale, CS_HighestX, CS_HighestY, CS_COUNT };

	struct Surface {
		CComPtr<ID3D11ShaderResourceView>  srv;
		CComPtr<ID3D11UnorderedAccessView> uav;
		HRESULT Create(ID3D11Device* device, DXGI_FORMAT format, UINT width, UINT height);
	};
	struct Result {
		Tex2D_t image;
		CComPtr<ID3D11UnorderedAccessView> uav;
	};

	CComPtr<ID3D11ComputeShader> m_shaders[CS_COUNT];
	CComPtr<ID3D11SamplerState>  m_samplers[2];
	CComPtr<ID3D11Buffer>        m_weights[NETWORKS][LAYERS + 1];
	CComPtr<ID3D11Buffer>        m_options;
	Surface m_layers[LAYERS];
	Surface m_highest[2];
	Result  m_results[2]; // same size, twice the size

	HRESULT m_status = S_FALSE; // S_FALSE until created, a failure is kept until Reset() or a new size
	UINT    m_width  = 0;
	UINT    m_height = 0;

	HRESULT Create(ID3D11Device* device);
	HRESULT CreateNetwork(ID3D11Device* device, Network network);
	void Dispatch(ID3D11DeviceContext* ctx, int shader, ID3D11Buffer* weights, ID3D11ShaderResourceView* source, UINT layers,
				  ID3D11ShaderResourceView* highest, ID3D11UnorderedAccessView* result, ID3D11UnorderedAccessView* highestOut);

public:
	// Releases all device objects.
	void Reset();
	// The result has the format R16G16B16A16_FLOAT and is valid until the next call with a network for the same size.
	// If it is not the final one, the alpha channel has the limit for the luma, and another network has to follow.
	HRESULT Run(ID3D11Device* device, ID3D11DeviceContext* ctx, Network network, bool final, const Tex2D_t& picture, Tex2D_t** ppResult);
};
