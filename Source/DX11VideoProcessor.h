/*
* (C) 2018-2026 see Authors.txt
*
* This file is part of MPC-BE.
*
* MPC-BE is free software; you can redistribute it and/or modify
* it under the terms of the GNU General Public License as published by
* the Free Software Foundation; either version 3 of the License, or
* (at your option) any later version.
*
* MPC-BE is distributed in the hope that it will be useful,
* but WITHOUT ANY WARRANTY; without even the implied warranty of
* MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
* GNU General Public License for more details.
*
* You should have received a copy of the GNU General Public License
* along with this program.  If not, see <http://www.gnu.org/licenses/>.
*
*/

#pragma once

#include <DXGI1_2.h>
#include <dxva2api.h>
#include <dxgi1_5.h>
#include <strmif.h>
#include <map>
#include "IVideoRenderer.h"
#include "Helper.h"
#include "DX11Helper.h"
#include "CnnUpscaler.h"
#include "Anime4K.h"
#include "FrameInterpolator.h"
#include "FieldMatcher.h"
#include "D3D11VP.h"
#include "D3DUtil/D3D11Font.h"
#include "D3DUtil/D3D11Geometry.h"
#include "VideoProcessor.h"
#include "SubPic/DX11SubPic.h"

#include <atomic>

#define TEST_SHADER 0

class CVideoRendererInputPin;

class CDX11VideoProcessor
	: public CVideoProcessor
{
private:
	friend class CVideoRendererInputPin;

	// Direct3D 11
	CComPtr<ID3D11Device1>        m_pDevice;
	CComPtr<ID3D11DeviceContext1> m_pDeviceContext;
	CComPtr<ID3D11SamplerState>   m_pSamplerPoint;
	CComPtr<ID3D11SamplerState>   m_pSamplerLinear;
	CComPtr<ID3D11SamplerState>   m_pSamplerDither;
	CComPtr<ID3D11BlendState>     m_pAlphaBlendState;
	CComPtr<ID3D11VertexShader>   m_pVS_Simple;
	CComPtr<ID3D11PixelShader>    m_pPS_Simple;
	CComPtr<ID3D11PixelShader>    m_pPS_BitmapToFrame;
	CComPtr<ID3D11PixelShader>    m_pPS_PgsToSdr;
	CComPtr<ID3D11InputLayout>    m_pVSimpleInputLayout;
	CComPtr<ID3D11Buffer>         m_pVertexBuffer;
	CComPtr<ID3D11Buffer>         m_pResizeShaderConstantBuffer;
	CComPtr<ID3D11Buffer>         m_pHalfOUtoInterlaceConstantBuffer;
	CComPtr<ID3D11Buffer>         m_pFinalPassConstantBuffer;

	DXGI_SWAP_EFFECT              m_UsedSwapEffect = DXGI_SWAP_EFFECT_DISCARD;

#if TEST_SHADER
	CComPtr<ID3D11PixelShader>    m_pPS_TEST;
#endif

	Tex11Video_t m_TexSrcVideo; // for copy of frame
	Tex2D_t m_TexConvertOutput;
	CCnnUpscaler m_cnn;
	CAnime4K m_anime4K[2]; // the second one doubles the size again
	Tex2D_t* m_pRestored = nullptr; // m_TexConvertOutput with repaired lines, owned by m_anime4K
	std::atomic<unsigned> m_cnnFrames{0};
	std::atomic<int> m_cnnActive{0};

	// Frame interpolation. Samples are requested early to show the pictures between the previous
	// and the new source picture before its time. Source pictures that are shown keep their time.
	CFrameInterpolator m_interpolator;
	CSearchEffort m_searchEffort;
	CInterpolationSchedule m_interpolationSchedule;
	bool m_bFrameInterpolation = false;
	bool m_bInterpolationStore = false;  // Process() has to hand the converted picture to m_interpolator
	bool m_bInterpolationClear = false;  // Process() has to clear the render target after the interpolation
	bool m_bInterpolationReuse = false;  // the picture has been converted for the one drawn before
	float m_interpolationPosition = 0;   // and, if not 0, to draw the picture at this position instead
	std::atomic<bool> m_bGeneratedPictureShown{false};
	REFERENCE_TIME m_rtPictureCost = 0; // average time to draw and present one picture, without the wait for its turn
	REFERENCE_TIME m_rtPreparation = 0; // time from the arrival of a sample until its pictures can be drawn, the longest one lately
	std::atomic<const wchar_t*> m_strInterpolationBypass{L"waiting"}; // nullptr if the current sample qualifies
	std::atomic<REFERENCE_TIME> m_rtSampleLead{0};
	bool m_bSampleDeliveredEarly = false;
	std::atomic<float> m_interpolationRatio{0};
	std::atomic<float> m_interpolationSourceRate{0}; // pictures per second, of the film if the video contains one
	bool m_bVPScalingAllowed = false; // by the settings. m_bVPScaling is off while pictures are interpolated.
	int m_iVPScalingDelay = 0;        // number of samples until it changes
	std::atomic<unsigned> m_interpolatedFrames{0};
	std::atomic<unsigned> m_interpolationSkips{0};
	std::atomic<bool>     m_bInterpolationLight{false}; // for the statistics

	// Film in interlaced video is interpolated from its own pictures. Other interlaced video is not interpolated.
	CFieldMatcher m_fieldMatcher;
	CPulldownTimes m_pulldownTimes;
	bool m_bFilmPicture = false;           // the current picture is m_fieldMatcher.Picture() instead of the last sample
	std::atomic<float> m_filmRate{0};      // pictures per second, 0 if the current sample is not film with 3 + 2 or 2 fields

	Tex2D_t m_TexResize;        // for intermediate result of two-pass resize
	CTex2DRing m_TexsPostScale;
	Tex2D_t m_TexDither;

	// for GetAlignmentSize()
	struct Alignment_t {
		Tex11Video_t texture;
		ColorFormat_t cformat = {};
		LONG cx = {};
	} m_Alignment;

	// D3D11 Video Processor
	CD3D11VP m_D3D11VP;

	CComPtr<ID3D11Buffer> m_pCorrectionConstants;
	CComPtr<ID3D11PixelShader> m_pPSCorrection;

	// per-frame measurement of the content peak, for the HDR to SDR conversion and local tone mapping
	CComPtr<ID3D11ComputeShader>        m_pCSHdrHist;
	CComPtr<ID3D11ComputeShader>        m_pCSHdrResolve;
	CComPtr<ID3D11Buffer>               m_pHdrHistBuffer;
	CComPtr<ID3D11UnorderedAccessView>  m_pHdrHistUAV;
	CComPtr<ID3D11Buffer>               m_pHdrStateBuffer;
	CComPtr<ID3D11UnorderedAccessView>  m_pHdrStateUAV;
	CComPtr<ID3D11ShaderResourceView>   m_pHdrStateSRV;
	CComPtr<ID3D11Buffer>               m_pHdrMeasureConstants;
	CComPtr<ID3D11Buffer>               m_pHdrResolveConstants;
	CComPtr<ID3D11Buffer>               m_pHdrStateStaging; // for the statistics only
	bool  m_bSdrMeasureActive     = false; // the measuring variant of the correction shader is in use
	bool  m_bHdrLocalMeasureActive = false; // the measuring variant of the local tone mapping shader is in use
	bool  m_bHdrStatsCopyPending  = false;
	float m_fHdrMeasuredPeakNits  = 0.0f;
	float m_fHdrSmoothedPeakNits  = 0.0f;

	struct HdrMeasureConstants_t {
		UINT rectOrigin[2];
		UINT rectSize[2];
	};
	struct HdrResolveConstants_t { // must match cbuffer ResolveConstants in cs_hdr_resolve.hlsl
		float frameTime;
		float releaseTime;
		float sceneCutPQ;
		float peakFraction;
		float windowTime;
		float peakFloor;
		float padding[2];
	};
	const wchar_t* m_strCorrection = nullptr;

	// HDR tonemapping
	struct HDRParamsConstantBuffer_t {
		float MasteringMinLuminanceNits;
		float MasteringMaxLuminanceNits;
		float maxCLL;
		float maxFALL;
		float displayMaxNits;
		UINT selection; // 1 = ACES, 2 = Reinhard, 3 = Habel, 4 = Möbius, 5 = BT2390, 6 = ST 2094-10
		float padding[2];
	};
	struct DoViDynamicConstantsBuffer_t {
		float trim_chroma_weight;
		float trim_saturation_gain;
		float trim_slope;
		float trim_offset;
		float trim_power;
		UINT enabled;
		float padding[2];
	};
	HDRParamsConstantBuffer_t m_lastHDRParamsConstantBuffer = {};
	DoViDynamicConstantsBuffer_t m_lastDoViDynamicConstantsBuffer = {};
	CComPtr<ID3D11Buffer> m_pHDR10ToneMappingConstants;
	CComPtr<ID3D11Buffer> m_pDoViDynamicConstants;
	CComPtr<ID3D11PixelShader> m_pPSHDR10ToneMapping;

	// D3D11 Shader Video Processor
	CComPtr<ID3D11PixelShader> m_pPSConvertColor;
	CComPtr<ID3D11PixelShader> m_pPSConvertColorDeint;
	struct {
		bool bEnable = false;
		ID3D11Buffer* pVertexBuffer = nullptr;
		ID3D11Buffer* pConstants = nullptr;
		void Release() {
			bEnable = false;
			SAFE_RELEASE(pVertexBuffer);
			SAFE_RELEASE(pConstants);
		}
	} m_PSConvColorData;

	CComPtr<ID3D11Buffer> m_pDoviCurvesConstantBuffer;

	CComPtr<ID3D11PixelShader> m_pShaderUpscaleX;
	CComPtr<ID3D11PixelShader> m_pShaderUpscaleY;
	CComPtr<ID3D11PixelShader> m_pShaderDownscaleX;
	CComPtr<ID3D11PixelShader> m_pShaderDownscaleY;

	std::vector<ExternalPixelShader11_t> m_pPreScaleShaders;
	std::vector<ExternalPixelShader11_t> m_pPostScaleShaders;
	CComPtr<ID3D11Buffer> m_pPostScaleConstants;
	CComPtr<ID3D11PixelShader> m_pPSHalfOUtoInterlace;
	CComPtr<ID3D11PixelShader> m_pPSFinalPass;

	CComPtr<IDXGIFactory2>   m_pDXGIFactory2;
	CComPtr<IDXGISwapChain1> m_pDXGISwapChain1;
	CComPtr<IDXGISwapChain4> m_pDXGISwapChain4;
	CComPtr<IDXGIOutput>    m_pDXGIOutput;
	DXGI_COLOR_SPACE_TYPE m_currentSwapChainColorSpace = DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709;

	// Input parameters
	DXGI_FORMAT m_srcDXGIFormat = DXGI_FORMAT_UNKNOWN;

	// D3D11 VP texture format
	DXGI_FORMAT m_D3D11OutputFmt = DXGI_FORMAT_UNKNOWN;

	// intermediate texture format
	DXGI_FORMAT m_InternalTexFmt = DXGI_FORMAT_B8G8R8A8_UNORM;

	// swap chain format
	DXGI_FORMAT m_SwapChainFmt = DXGI_FORMAT_B8G8R8A8_UNORM;
	UINT32 m_DisplayBitsPerChannel = 8;

	D3D11_VIDEO_FRAME_FORMAT m_SampleFormat = D3D11_VIDEO_FRAME_FORMAT_PROGRESSIVE;

	CComPtr<IDXGIFactory1> m_pDXGIFactory1;

	bool m_bSubPicWasRendered = false;

	// AlphaBitmap
	Tex2D_t m_TexAlphaBitmap;
	CComPtr<ID3D11Buffer> m_pAlphaBitmapVertex;

	// Statistics
	CD3D11Rectangle m_StatsBackground;
	CD3D11Font      m_Font3D;
	CD3D11Rectangle m_Rect3D;
	CD3D11Rectangle m_Underlay;
	CD3D11Lines     m_Lines;
	CD3D11Polyline  m_SyncLine;

	bool m_bExclusiveScreen = false;
	bool m_bFullScreen = false;

	int m_iVPSuperRes = SUPERRES_Disable;
	bool m_bVPUseSuperRes = false; // but it is not exactly

	bool m_bVPRTXVideoHDR = false;
	bool m_bVPUseRTXVideoHDR = false;

	bool m_bHdrPassthroughSupport             = false;
	std::atomic_bool m_bHdrDisplaySwitching   = false; // switching HDR display in progress
	bool m_bHdrDisplayModeEnabled             = false;
	bool m_bHdrAllowSwitchDisplay             = true;
	bool m_bACMEnabled                        = false;

	UINT m_srcVideoTransferFunction = 0; // need a description or rename

	std::map<std::wstring, bool> m_hdrModeSavedState;
	std::map<std::wstring, bool, std::less<>> m_hdrModeStartState;

	struct HDRMetadata {
		DXGI_HDR_METADATA_HDR10 hdr10 = {};
		bool bValid = false;
	};
	HDRMetadata m_hdr10 = {};
	HDRMetadata m_lastHdr10 = {};
	HDR10Luminance m_sdrLuminance;

	UINT m_DoviMaxMasteringLuminance = 0;
	UINT m_DoviMinMasteringLuminance = 0;
	UINT m_DoviMaxContentLightLevel = 0;
	UINT m_DoviMaxFrameAverageLightLevel = 0;

	struct DoviExtensionMetadata_t {
		struct L1_t {
			uint16_t min_pq = 0;
			uint16_t max_pq = 0;
			uint16_t avg_pq = 0;
			bool present = false;

			bool operator==(const L1_t& other) const {
				return min_pq == other.min_pq && max_pq == other.max_pq && avg_pq == other.avg_pq;
			}
			bool operator!=(const L1_t& other) const {
				return !(*this == other);
			}
		};
		L1_t L1;
		L1_t L1Cached;

		struct L2_t {
			float trim_slope = 0.f;
			float trim_offset = 0.f;
			float trim_power = 0.f;
			float trim_saturation_gain = 0.f;
			float trim_chroma_weight = 0.f;
			bool present = false;
		};
		L2_t L2;
	} m_DoviExtensionMetadata;

	HMONITOR m_lastFullscreenHMonitor = nullptr;

	D3DCOLOR m_dwStatsTextColor = D3DCOLOR_XRGB(255, 255, 255);

	// SubPic
	CComPtr<CDX11SubPicAllocator> m_pSubPicAllocator;
	bool m_bCallbackDeviceIsSet = false;
	void SetCallbackDevice();
	void UpdateSubPic();

	std::atomic_bool m_bDisplayModeChangeAfterHDRToggle = false;
	CCritSec m_HDRToggleLock;

	bool m_bHDRModeChangeOutside = false;

	void FillDisplayParams();

public:
	CDX11VideoProcessor(CMpcVideoRenderer* pFilter, const Settings_t& config, HRESULT& hr);
	~CDX11VideoProcessor() override;

	int Type() override { return VP_DX11; }

	HRESULT Init(const HWND hwnd, const bool displayHdrChanged, bool* pChangeDevice = nullptr) override;
	bool Initialized() const;

private:
	void ReleaseVP();
	void ReleaseDevice();
	void ReleaseSwapChain();

	UINT GetPostScaleSteps();

	HRESULT CreatePShaderFromResource(ID3D11PixelShader** ppPixelShader, UINT resid);
	void SetShaderConvertColorParams();
	float GetSdrToneMappingPeak() const;
	bool HdrMeasureSupported() const;
	HRESULT InitHdrMeasure();
	void ReleaseHdrMeasure();
	HRESULT MeasureHdrPeak(const Tex2D_t& tex, const CRect& rect);
	void ReadHdrMeasureStats();
	void SetShaderLuminanceParams();

	int HdrLocalToneMappingType() const;
	HRESULT CreateHDR10ToneMappingShader();
	void SetHDR10ShaderParams(float, float, float, float, float, int);
	void SetDolbyVisionDynamicParams();

	HRESULT SetShaderDoviCurvesPoly();
	HRESULT SetShaderDoviCurves();

	void UpdateTexParams(int cdepth);
	void UpdateRenderRect();
	void UpdateScalingStrings();

	void CalcStatsParams() override;

	HRESULT MemCopyToTexSrcVideo(const BYTE* srcData, const int srcPitch);

	bool Preferred10BitOutput() const {
		return m_DisplayBitsPerChannel >= 10 && (m_InternalTexFmt == DXGI_FORMAT_R10G10B10A2_UNORM || m_InternalTexFmt == DXGI_FORMAT_R16G16B16A16_FLOAT);
	}

	bool HandleHDRToggle();
	bool ToggleHDR(const DisplayConfig_t& displayConfig, const bool bEnableAdvancedColor);

public:
	HRESULT SetDevice(ID3D11Device *pDevice, ID3D11DeviceContext *pContext);
	HRESULT InitSwapChain(bool bWindowChanged);
	// With two buffers the GPU has to wait for the display before it can draw into one again. The film detection, which comes after
	// that in its queue, would get its result up to one refresh later.
	UINT GetFlipBuffers() const { return m_bFrameInterpolation ? 3 : 2; }

	BOOL VerifyMediaType(const CMediaType* pmt) override;
	BOOL InitMediaType(const CMediaType* pmt) override;

	HRESULT InitializeD3D11VP(const FmtConvParams_t& params, const UINT width, const UINT height, const CMediaType* pmt);
	HRESULT InitializeTexVP(const FmtConvParams_t& params, const UINT width, const UINT height);
	void UpdatFrameProperties(); // use this after receiving modified frame from hardware decoder

	BOOL GetAlignmentSize(const CMediaType& mt, SIZE& Size) override;

	HRESULT ProcessSample(IMediaSample* pSample) override;
	REFERENCE_TIME GetSampleLead() override { return m_rtSampleLead; }
	bool IsGeneratedPictureShown() override { return m_bGeneratedPictureShown; }
	bool IsFrameInterpolationActive() override { return m_bFrameInterpolation && !m_strInterpolationBypass.load(); }
	bool GetFrameInterpolationRates(double& source, double& output) override;
	HRESULT CopySample(IMediaSample* pSample);
	const wchar_t* GetInterpolationBypass(const REFERENCE_TIME rtPictureDur, const bool bFilm);
	bool DetectFilm(IMediaSample* pSample, const REFERENCE_TIME rtStart, const REFERENCE_TIME rtFrameDur, const REFERENCE_TIME rtFieldDur);
	REFERENCE_TIME GetEarliness() const { return m_uHalfRefreshPeriodMs * 10000LL; }
	// How much earlier than a source picture the first one that is interpolated before it has to be drawn.
	REFERENCE_TIME GetPictureLead(const REFERENCE_TIME rtPictureDur) const {
		const auto& schedule = m_interpolationSchedule;
		return rtPictureDur * (schedule.Num() - schedule.Next()) / schedule.Num() + GetEarliness();
	}
	HRESULT RenderFilm(const REFERENCE_TIME rtStart, const REFERENCE_TIME rtFieldDur, const REFERENCE_TIME rtPictureDur);
	bool IsConvertOutputPQ();
	void UpdateSuperRes(const int cdepth);
	HRESULT RenderInterpolated(const REFERENCE_TIME rtStart, const REFERENCE_TIME rtFrameDur);
	// Render: 1 - render first fied or progressive frame, 2 - render second fied, 0 or other - forced repeat of render.
	HRESULT Render(int field, const REFERENCE_TIME frameStartTime) override;
	HRESULT FillBlack() override;

	void SetVideoRect(const CRect& videoRect)      override;
	HRESULT SetWindowRect(const CRect& windowRect) override;
	HRESULT Reset(bool bDisplayModeChange) override;
	bool IsInit() const override { return m_bHdrDisplaySwitching; }
	bool IsOwnDisplayChange() override {
		return m_bHdrDisplaySwitching || m_bDisplayModeChangeAfterHDRToggle.exchange(false);
	}

	HRESULT GetCurentImage(long *pDIBImage) override;
	HRESULT GetDisplayedImage(BYTE **ppDib, unsigned* pSize) override;
	HRESULT GetVPInfo(std::wstring& str) override;

	// Settings
	void Configure(const Settings_t& config) override;

	void SetRotation(int value) override;
	void SetStereo3dTransform(int value) override;

	void Flush() override;
	void ResetStreamMetadata() override;

	void ClearPreScaleShaders() override;
	void ClearPostScaleShaders() override;

	HRESULT AddPreScaleShader(const std::wstring& name, const std::string& srcCode) override;
	HRESULT AddPostScaleShader(const std::wstring& name, const std::string& srcCode) override;

	ISubPicAllocator* GetSubPicAllocator() override;

	void SwitchFullScreen(bool set) override;


private:
	void UpdateTexures();
	void UpdatePostScaleTexures();
	void UpdateUpscalingShaders();
	void ResetCnn();
	bool IsCnnInput(const Tex2D_t& Tex) const;
	bool UseAnime4K(const Tex2D_t& Tex, const CRect& srcRect, const CRect& dstRect, const int rotation) const;
	void UpscaleAnime4K(Tex2D_t*& pTex, CRect& srcRect, const CRect& dstRect, const int rotation);
	void UpdateDownscalingShaders();
	HRESULT UpdateConvertColorShader();
	void UpdateBitmapShader();

	void ClearRenderTarget(ID3D11Texture2D* pRenderTarget);
	HRESULT D3D11VPPass(ID3D11Texture2D* pRenderTarget, const CRect& srcRect, const CRect& dstRect, const bool second);
	HRESULT ConvertColorPass(ID3D11Texture2D* pRenderTarget);
	HRESULT ResizeShaderPass(const Tex2D_t& Tex, ID3D11Texture2D* pRenderTarget, const CRect& srcRect, const CRect& dstRect, const int rotation);
	HRESULT FinalPass(const Tex2D_t& Tex, ID3D11Texture2D* pRenderTarget, const CRect& srcRect, const CRect& dstRect);

	void DrawSubtitles(ID3D11Texture2D* pRenderTarget);
	HRESULT Process(ID3D11Texture2D* pRenderTarget, const CRect& srcRect, const CRect& dstRect, const bool second);

	HRESULT AlphaBlt(ID3D11ShaderResourceView* pShaderResource, ID3D11Texture2D* pRenderTarget,
					 ID3D11Buffer* pVertexBuffer, D3D11_VIEWPORT* pViewPort,
					 ID3D11SamplerState* pSampler);
	HRESULT TextureCopyRect(const Tex2D_t& Tex, ID3D11Texture2D* pRenderTarget,
							const CRect& srcRect, const CRect& destRect,
							ID3D11PixelShader* pPixelShader, ID3D11Buffer* pConstantBuffer,
							const int iRotation, const bool bFlip);

	HRESULT TextureResizeShader(const Tex2D_t& Tex, ID3D11Texture2D* pRenderTarget,
								const CRect& srcRect, const CRect& destRect,
								ID3D11PixelShader* pPixelShader,
								const int iRotation, const bool bFlip);

	void UpdateStatsPresent();
	void UpdateStatsStatic() override;
	//void UpdateStatsPostProc();
	HRESULT DrawStats(ID3D11Texture2D* pRenderTarget);

	bool m_bHooksInstalled = false;

public:
	// IMFVideoProcessor
	STDMETHODIMP SetProcAmpValues(DWORD dwFlags, DXVA2_ProcAmpValues *pValues) override;

	// IMFVideoMixerBitmap
	STDMETHODIMP SetAlphaBitmap(const MFVideoAlphaBitmap *pBmpParms) override;
	STDMETHODIMP UpdateAlphaBitmapParameters(const MFVideoAlphaBitmapParams *pBmpParms) override;
};
