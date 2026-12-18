#pragma once

#include "DX11Helper.h"

// Recognizes film in interlaced video. A film picture takes alternately 3 and 2 fields (24 pictures per second) or always 2 fields
// (30 or 25). Fields of different pictures show combing where something moves. So the combing of each field with the next one has to
// appear only at the places that fit to one of these patterns. In video each field has its own time, and all of them are combed.
class CFilmCadence
{
public:
	// Numbers of blocks with clear and with strong combing.
	struct Pair { UINT combed, strong; };
	// The fields that make a whole picture: both of the latest frame, or its earlier field with the later one of the previous frame.
	enum Weave { None, Inside, Across };

	void Reset();
	// Adds the next frame, "across" is its earlier field with the later field of the previous frame.
	void Add(const Pair& across, const Pair& inside);

	// The video shows film. Nothing is known about video without motion, it keeps the last result.
	bool Locked() const { return m_pattern >= 0; }
	// Number of fields for each picture, on average.
	float Fields() const { return Period() / 2.0f + (Period() == 2); }
	// How to get the picture that the latest frame completes.
	Weave Picture() const { return Locked() ? Step(Position(0)).weave : None; }
	// Whether these two fields match. A single failure is tolerated, e.g. a caption that appears at any field.
	bool IsClean() const { return m_clean[Picture() == Inside]; }
	// The time of this picture in fields after the beginning of the latest frame. The pictures are evenly spaced, and
	// none is earlier than its first field.
	float Start() const { return Step(Position(0)).start; }
	// The next picture after the latest frame: the number of frames until it is complete, and its time like above.
	struct Upcoming { int frames; float start; };
	Upcoming Next() const;
	// Nothing indicates that a picture is spread over two frames.
	bool WholeFrames() const { return !Locked() || (Period() == 2 && Picture() == Inside); }

private:
	static constexpr int PATTERNS = 7; // 5 phases of 3 + 2 fields, 2 phases of 2 fields
	struct Step_t { Weave weave; float start; };

	struct Evidence {
		int support  = 0;       // pictures that began where they have to, since the last contradiction
		int clean    = 0;       // field pairs since the last contradiction
		UINT last[2] = {};      // combing of the last two pairs of different pictures
	} m_evidence[PATTERNS];
	int  m_pattern  = -1;
	int  m_sinceBad = 0;        // pairs since the last one that should have matched, but did not
	int  m_field    = 0;        // number of the earlier field of the latest frame, modulo 10
	bool m_clean[2] = {};

	static int Position(int pattern, int field) { return pattern < 5 ? (field + 10 - pattern) % 5 : (field + pattern) % 2; }
	static const Step_t& StepOf(int pattern, int position);
	int Period() const { return m_pattern < 5 ? 5 : 2; }
	int Position(int ahead) const { return Position(m_pattern, m_field + ahead); }
	const Step_t& Step(int position) const { return StepOf(m_pattern, position); }
	bool AddPair(const Pair& pair, int field);
};

// Film may also come as whole pictures that are shown for 3 and 2 fields in turn. Interpolated pictures between such times would be
// unevenly spaced, so this finds the even ones. None is earlier than the original one.
class CPulldownTimes
{
	REFERENCE_TIME m_time    = 0;
	REFERENCE_TIME m_last[3] = {}; // how long the pictures before the latest one were shown, the latest of them first

public:
	// Adds the time of the next picture. A picture that is delivered again changes nothing.
	void Add(REFERENCE_TIME time);
	// The last pictures were shown for 3 and 2 fields in turn.
	bool Found() const;
	// The even duration of all pictures, and how much later the latest one has to be shown. Only valid if found.
	REFERENCE_TIME Duration() const { return (m_last[0] + m_last[1]) / 2; }
	REFERENCE_TIME Delay() const { return std::max(0LL, (m_last[1] - m_last[0]) / 2); }
};

// Keeps the last two frames of interlaced NV12, P010 or P016 video, measures their combing and restores the film pictures.
class CFieldMatcher
{
	enum { CS_Comb, CS_Weave, CS_COUNT };

	struct Frame {
		CComPtr<ID3D11Texture2D> texture;
		CComPtr<ID3D11ShaderResourceView> luma, chroma;
	};
	struct Combs {
		CComPtr<ID3D11ShaderResourceView>  srv;
		CComPtr<ID3D11UnorderedAccessView> uav;
	};

	CComPtr<ID3D11ComputeShader> m_shaders[CS_COUNT];
	CComPtr<ID3D11Buffer> m_constants;
	CComPtr<ID3D11Buffer> m_counts;
	CComPtr<ID3D11UnorderedAccessView> m_countsUAV;
	CComPtr<ID3D11Buffer> m_staging;

	Frame m_frames[2];
	Combs m_combs[3];
	CComPtr<ID3D11Texture2D> m_picture;
	CComPtr<ID3D11UnorderedAccessView> m_pictureLuma, m_pictureChroma;

	D3D11_TEXTURE2D_DESC m_desc = {};
	HRESULT m_status = S_FALSE; // S_FALSE until created, a failure is kept until Reset() or a new format
	UINT m_number    = 0;       // of the latest frame
	UINT m_count     = 0;       // frames without a gap
	bool m_bottomFirst = false; // the bottom field is the earlier one
	REFERENCE_TIME m_time = 0;
	int  m_marks   = 0;         // consecutive frames marked as progressive, up to the number that is needed
	bool m_whole   = false;
	bool m_pending = false;     // the combing of the latest frame is not read yet
	CFilmCadence m_cadence;

	HRESULT Create(ID3D11Device* device);
	void Release();
	void Measure(ID3D11DeviceContext* ctx);
	HRESULT Judge(ID3D11DeviceContext* ctx);
	void Dispatch(ID3D11DeviceContext* ctx, int shader, bool across, UINT x, UINT y);

public:
	// Releases all device objects.
	void Reset();
	// Keeps the device objects but not the frames, for use after a discontinuity.
	void Forget();

	// Copies the next frame and updates the cadence. Waits for the GPU, except for whole pictures: they are shown in any case,
	// and their result is read with the next frame. A frame that is delivered again changes nothing.
	// Some frames of a mixed stream may be marked as progressive, they say nothing about the field order.
	HRESULT Add(ID3D11Device* device, ID3D11DeviceContext* ctx, ID3D11Texture2D* source, UINT slice, UINT width, UINT height,
				D3D11_VIDEO_FRAME_FORMAT format, REFERENCE_TIME time, REFERENCE_TIME duration);
	const CFilmCadence& Cadence() const { return m_cadence; }
	// The frames have been marked as progressive for a while, and their fields do not contradict. So each of them is a picture.
	bool WholeFrames() const { return m_whole; }
	// Puts the picture together that the latest frame completes.
	HRESULT Weave(ID3D11DeviceContext* ctx);
	// The last picture. It is valid until the next call of Weave().
	ID3D11Texture2D* Picture() const { return m_picture; }
};
