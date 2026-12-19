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
	// Goes on to the next frame, which begins this number of fields after the latest one. It is expected to fit until it is judged.
	void Advance(int fields);
	// Adds the combing of the frame with this number of its earlier field, "across" is that one with the later field of the previous
	// frame. The frames have to be judged in order, but the latest ones may still be missing.
	void Judge(int field, const Pair& across, const Pair& inside);
	// The pictures are known to take 3 and 2 fields, and the latest frame begins at this position of the 5 fields.
	void Follow(int position);
	// Number of the earlier field of the latest frame, modulo 10.
	int Field() const { return m_field; }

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
	// The next picture after the latest frame: the number of frames until it is complete, and its time like above. The latest
	// frame is shown for this number of fields.
	struct Upcoming { int frames; float start; };
	Upcoming Next(int fields) const;
	// The latest frame can be a whole picture that is shown for 3 fields.
	bool MayRepeat() const { return Locked() && Period() == 5 && Position(0) == 0; }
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
	int  m_field    = 0;
	bool m_clean[2] = {};

	static int Position(int pattern, int field) { return pattern < 5 ? (field + 10 - pattern) % 5 : (field + pattern) % 2; }
	static const Step_t& StepOf(int pattern, int position);
	int Period() const { return m_pattern < 5 ? 5 : 2; }
	int Position(int ahead) const { return Position(m_pattern, m_field + ahead); }
	const Step_t& Step(int position) const { return StepOf(m_pattern, position); }
	bool AddPair(const Pair& pair, int field);
};

// Counts the fields between frames. An average would be wrong for a while after each change between film that comes as whole
// pictures, which are shown for 3 and 2 fields in turn, and film in interlaced frames, which always take 2.
class CPulldownTimes
{
	bool           m_hasTime = false;
	REFERENCE_TIME m_time    = 0;
	REFERENCE_TIME m_field   = 0; // duration of a field, 0 if unknown
	int m_last[3] = {};           // how many fields the frames before the latest one were shown, the latest of them first, 0 if unknown

public:
	void Reset();
	// Adds the time of the next frame. A frame that is delivered again changes nothing.
	void Add(REFERENCE_TIME time);
	// How many fields the previous frame was shown, 2 or 3, or 0 if unknown.
	int Fields() const { return m_last[0]; }
	REFERENCE_TIME FieldDuration() const { return m_field; }
	// The last frames were shown for 3 and 2 fields in turn. Interpolated pictures between such times would be unevenly spaced.
	bool Found() const { return m_last[0] + m_last[1] == 5 && m_last[0] == m_last[2]; }
	// The position of the latest frame in these 5 fields, and how much later it has to be shown. This makes the pictures even, with
	// the same times as those that CFilmCadence finds.
	int Position() const { return m_last[0] == 3 ? 3 : 0; }
	REFERENCE_TIME Delay() const { return Position() ? m_field / 2 : m_field; }
	REFERENCE_TIME NextDelay() const { return Position() ? m_field : m_field / 2; }
	// The even duration of the last pictures if each frame is one, 0 if unknown.
	REFERENCE_TIME Duration() const { return Found() ? m_field * 5 / 2 : m_last[0] == 2 && m_last[1] == 2 ? m_field * 2 : 0; }
};

// Keeps the last two frames of interlaced NV12, P010 or P016 video, measures their combing and restores the film pictures.
class CFieldMatcher
{
	enum { CS_Comb, CS_Weave, CS_COUNT };
	enum { RESULTS = 4 };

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
	CComPtr<ID3D11Buffer> m_results[RESULTS];
	int  m_fields[RESULTS] = {}; // which frames they belong to
	UINT m_result  = 0;          // the latest one
	UINT m_pending = 0;          // how many are not read yet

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
	CFilmCadence m_cadence;

	HRESULT Create(ID3D11Device* device);
	void Release();
	void Measure(ID3D11DeviceContext* ctx);
	HRESULT Judge(ID3D11DeviceContext* ctx, bool wait);
	void Dispatch(ID3D11DeviceContext* ctx, int shader, bool across, UINT x, UINT y);

public:
	// Releases all device objects.
	void Reset();
	// Keeps the device objects but not the frames, for use after a discontinuity.
	void Forget();

	// Copies the next frame and starts to measure it. The cadence goes on as expected until the result is read, the next call does
	// that if it is there. A frame that is delivered again changes nothing. "times" already contains this frame.
	// Some frames of a mixed stream may be marked as progressive, they say nothing about the field order.
	HRESULT Add(ID3D11Device* device, ID3D11DeviceContext* ctx, ID3D11Texture2D* source, UINT slice, UINT width, UINT height,
				D3D11_VIDEO_FRAME_FORMAT format, REFERENCE_TIME time, REFERENCE_TIME duration, const CPulldownTimes& times);
	// The result of the latest frame is missing and decides how it is shown.
	bool IsResultNeeded() const { return m_pending && !m_whole && m_cadence.Picture() != CFilmCadence::None; }
	// Waits for the results until this tick. If the one of the latest frame is not there in time, its picture is taken as expected.
	HRESULT Wait(ID3D11DeviceContext* ctx, uint64_t tick);
	const CFilmCadence& Cadence() const { return m_cadence; }
	// Each frame is a picture. They have been marked as progressive for a while, and their fields do not contradict, or they are also
	// shown for 3 and 2 fields in turn, which is only possible for whole pictures.
	bool WholeFrames() const { return m_whole; }
	// Puts the picture together that the latest frame completes.
	HRESULT Weave(ID3D11DeviceContext* ctx);
	// The last picture. It is valid until the next call of Weave().
	ID3D11Texture2D* Picture() const { return m_picture; }
};
