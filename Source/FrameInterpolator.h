#pragma once

#include "DX11Helper.h"

// Generates the picture halfway between two consecutive progressive pictures with compute shaders.
// Nothing older than the previous picture is kept. Requires feature level 11_0.
class CFrameInterpolator
{
	enum { LEVELS = 4 };
	enum { CS_Luma, CS_Down, CS_Detect, CS_SearchFirst, CS_Search, CS_Midpoint, CS_Synth, CS_COUNT };

	struct Surface {
		UINT w = 0, h = 0;
		CComPtr<ID3D11ShaderResourceView>  srv;
		CComPtr<ID3D11UnorderedAccessView> uav;
		HRESULT Create(ID3D11Device* device, DXGI_FORMAT format, UINT width, UINT height);
	};
	struct Picture {
		Tex2D_t image;
		Surface luma[LEVELS];
	};

	CComPtr<ID3D11ComputeShader> m_shaders[CS_COUNT];
	CComPtr<ID3D11SamplerState>  m_linear;

	Picture  m_pictures[2];
	Surface  m_flow[LEVELS];
	Surface  m_motion;
	Surface  m_cut;
	Tex2D_t  m_result;
	CComPtr<ID3D11UnorderedAccessView> m_resultUAV;

	HRESULT  m_status = S_FALSE; // S_FALSE until created, a failure is kept until Reset()
	int      m_latest = 0;
	int      m_count  = 0;
	REFERENCE_TIME m_time = 0;

	HRESULT Create(ID3D11Device* device, const D3D11_TEXTURE2D_DESC& desc);
	void Run(ID3D11DeviceContext* ctx, int shader, UINT x, UINT y,
			 std::initializer_list<ID3D11ShaderResourceView*> inputs,
			 ID3D11UnorderedAccessView* luma, ID3D11UnorderedAccessView* vectors, ID3D11UnorderedAccessView* image);
	void Unbind(ID3D11DeviceContext* ctx);

public:
	// Releases all device objects.
	void Reset();
	// Keeps the device objects but not the pictures, for use after a discontinuity.
	void Forget() { m_count = 0; }

	bool Failed() const { return FAILED(m_status); }
	bool HasPicture() const { return m_count > 0; }
	// Stream time of the latest picture.
	REFERENCE_TIME LatestTime() const { return m_time; }

	// Copies the next picture and prepares its luma pyramid.
	HRESULT Store(ID3D11Device* device, ID3D11DeviceContext* ctx, const Tex2D_t& picture, REFERENCE_TIME time);
	// Returns the picture halfway between the last two stored ones. It is valid until the next call.
	HRESULT Interpolate(ID3D11DeviceContext* ctx, Tex2D_t** ppResult);
};
