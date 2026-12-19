/*
 * Shared helpers for MpcVideoRendererTests (fork addition).
 */

#pragma once

#include <windows.h>
#include <cstdint>
#include <cstring>
#include <string>

namespace testenv {

// Path of the built renderer (.ax) used by the filter tests.
const std::wstring& FilterPath();

// A buffer whose last byte is directly followed by a PAGE_NOACCESS page, so reading or
// writing even one byte past the end raises an access violation.
class GuardedBuffer
{
	BYTE* m_base = nullptr;
	size_t m_reserved = 0;
	BYTE* m_data = nullptr;
	size_t m_size = 0;

public:
	explicit GuardedBuffer(size_t size)
		: m_size(size)
	{
		SYSTEM_INFO si;
		GetSystemInfo(&si);
		const size_t page = si.dwPageSize;
		const size_t dataPages = (size + page - 1) / page;
		m_reserved = (dataPages + 1) * page;
		m_base = (BYTE*)VirtualAlloc(nullptr, m_reserved, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
		if (m_base) {
			DWORD old;
			VirtualProtect(m_base + dataPages * page, page, PAGE_NOACCESS, &old);
			m_data = m_base + dataPages * page - size;
		}
	}
	~GuardedBuffer() {
		if (m_base) {
			VirtualFree(m_base, 0, MEM_RELEASE);
		}
	}
	GuardedBuffer(const GuardedBuffer&) = delete;
	GuardedBuffer& operator=(const GuardedBuffer&) = delete;

	BYTE* data() const { return m_data; }
	size_t size() const { return m_size; }
	bool valid() const { return m_data != nullptr; }
};

// Deterministic test pattern.
inline void FillPattern(BYTE* p, size_t size, uint32_t seed)
{
	uint32_t x = seed * 2654435761u + 0x9e3779b9u;
	for (size_t i = 0; i < size; i++) {
		x ^= x << 13; x ^= x >> 17; x ^= x << 5;
		p[i] = (BYTE)x;
	}
}

inline uint16_t Rd16(const BYTE* p) { uint16_t v; memcpy(&v, p, 2); return v; }
inline uint32_t Rd32(const BYTE* p) { uint32_t v; memcpy(&v, p, 4); return v; }

inline UINT AlignUp(UINT v, UINT a) { return (v + a - 1) / a * a; }

} // namespace testenv
