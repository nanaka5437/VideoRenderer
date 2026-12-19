#pragma once

#include "DX11Helper.h"

// Chooses the pictures to show for a source frame rate and a display refresh rate: "num" pictures for every "den" source frames.
// The unit of the positions is 1 / num of a source frame, so consecutive pictures are "den" apart. They count from the previous
// source picture, the latest one is at "num".
class CInterpolationSchedule
{
	int m_num  = 1;
	int m_den  = 1;
	int m_next = 1;

public:
	// Returns false if no pictures are missing.
	bool SetRates(double refreshRate, double frameRate);
	// Starts over after the latest source picture.
	void Restart() { m_next = m_den; }
	// Continues after the pictures up to the latest source picture.
	void Advance() { while (m_next <= m_num) m_next += m_den; m_next -= m_num; }

	int Num() const { return m_num; }
	int Den() const { return m_den; }
	// Position of the next picture.
	int Next() const { return m_next; }
};

// Decides whether the GPU is too slow for the full motion search. Pictures have to get lost and the GPU has to be the reason, because
// the lighter search finds slightly worse vectors. It is kept until the GPU has become clearly faster, so that it does not alternate.
class CSearchEffort
{
	double m_load     = 0;
	int    m_timed    = 0;
	int    m_pictures = 0;
	int    m_lost     = 0;
	bool   m_light    = false;

	void Count();

public:
	// GPU time for the search and the first picture after it, in relation to the time between two pictures.
	void Add(double load);
	// There was no time to generate the pictures before a source picture.
	void Lost() { m_lost++; Count(); }
	bool Light() const { return m_light; }
};

// Generates pictures between two consecutive progressive pictures with compute shaders.
// Nothing older than the previous picture is kept. Requires feature level 11_0.
class CFrameInterpolator
{
	enum { LEVELS = 4 };
	enum { CS_Luma, CS_Down, CS_Detect, CS_SearchFirst, CS_Search, CS_Motion, CS_Compare, CS_Doubt, CS_Synth, CS_COUNT };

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
	struct Timer {
		CComPtr<ID3D11Query> disjoint, begin, end;
		bool pending = false;
	};

	CComPtr<ID3D11ComputeShader> m_shaders[CS_COUNT];
	CComPtr<ID3D11SamplerState>  m_linear;
	CComPtr<ID3D11Buffer>        m_constants;

	Picture  m_pictures[2];
	Surface  m_flow[LEVELS];
	Surface  m_motion;
	Surface  m_difference;
	Surface  m_doubt;
	Surface  m_cut;
	Tex2D_t  m_result;
	CComPtr<ID3D11UnorderedAccessView> m_resultUAV;

	HRESULT  m_status = S_FALSE; // S_FALSE until created, a failure is kept until Reset()
	UINT     m_width  = 0;
	UINT     m_height = 0;
	DXGI_FORMAT m_format = DXGI_FORMAT_UNKNOWN;
	bool     m_pq     = false;   // the pictures have PQ transfer function
	int      m_latest = 0;
	int      m_count  = 0;
	bool     m_searched = false; // m_flow and m_cut belong to the last two pictures
	bool     m_light  = false;   // for the next search
	int      m_finest = 0;       // level at which the last search ended
	Timer    m_timers[4];        // the results arrive some pictures later
	REFERENCE_TIME m_time = 0;

	HRESULT Create(ID3D11Device* device, const D3D11_TEXTURE2D_DESC& desc);
	void SetConstants(ID3D11DeviceContext* ctx, float position);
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

	// Leaves out the finest level of the search, which takes the most time. It applies from the next pair of pictures on.
	void SetLight(bool light) { m_light = light; }
	// Returns true for each search that the GPU has finished since, with the time in ms for it and the first picture after it.
	bool ReadTime(ID3D11DeviceContext* ctx, double& time);

	// Copies the next picture and prepares its luma pyramid. "pq" tells whether it has PQ transfer function or a gamma curve.
	HRESULT Store(ID3D11Device* device, ID3D11DeviceContext* ctx, const Tex2D_t& picture, REFERENCE_TIME time, bool pq);
	// Returns the picture at a position between the last two stored ones, 0 = earlier, 1 = later. It is valid until the next call.
	// Further pictures between the same two take less time than the first one.
	HRESULT Interpolate(ID3D11DeviceContext* ctx, float position, Tex2D_t** ppResult);
};
