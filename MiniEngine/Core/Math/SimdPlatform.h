#pragma once
// @uml-node: SimdPlatform
// @uml-phase: P0
// @uml-status: new
// Portable SIMD, half-float, non-temporal memory, CRC32, and bit-scan primitives for x64 and ARM64.

#include <DirectXMath.h>
#include <DirectXPackedVector.h>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <cstring>

#if defined(_M_X64) || defined(_M_AMD64)
#include <immintrin.h>
#elif defined(_M_ARM64) && defined(__has_include)
#if __has_include(<arm64intr.h>)
#include <arm64intr.h>
#endif
#endif

namespace SimdPlatform
{
    inline void MemCopyNonTemporal(void* __restrict dst, const void* __restrict src, size_t numQuadwords)
    {
#if defined(_M_X64) || defined(_M_AMD64)
        __m128i* __restrict destPtr = reinterpret_cast<__m128i* __restrict>(dst);
        const __m128i* __restrict srcPtr = reinterpret_cast<const __m128i* __restrict>(src);

        size_t initialQuadwords = (4 - ((size_t)srcPtr >> 4) & 3) & 3;
        if (initialQuadwords > numQuadwords)
            initialQuadwords = numQuadwords;

        switch (initialQuadwords)
        {
        case 3: _mm_stream_si128(destPtr + 2, _mm_load_si128(srcPtr + 2)); [[fallthrough]];
        case 2: _mm_stream_si128(destPtr + 1, _mm_load_si128(srcPtr + 1)); [[fallthrough]];
        case 1: _mm_stream_si128(destPtr + 0, _mm_load_si128(srcPtr + 0)); [[fallthrough]];
        default: break;
        }

        if (numQuadwords == initialQuadwords)
        {
            _mm_sfence();
            return;
        }

        destPtr += initialQuadwords;
        srcPtr += initialQuadwords;
        numQuadwords -= initialQuadwords;

        const size_t cacheLines = numQuadwords >> 2;
        switch (cacheLines)
        {
        default:
        case 10: _mm_prefetch(reinterpret_cast<const char*>(srcPtr + 36), _MM_HINT_NTA); [[fallthrough]];
        case 9:  _mm_prefetch(reinterpret_cast<const char*>(srcPtr + 32), _MM_HINT_NTA); [[fallthrough]];
        case 8:  _mm_prefetch(reinterpret_cast<const char*>(srcPtr + 28), _MM_HINT_NTA); [[fallthrough]];
        case 7:  _mm_prefetch(reinterpret_cast<const char*>(srcPtr + 24), _MM_HINT_NTA); [[fallthrough]];
        case 6:  _mm_prefetch(reinterpret_cast<const char*>(srcPtr + 20), _MM_HINT_NTA); [[fallthrough]];
        case 5:  _mm_prefetch(reinterpret_cast<const char*>(srcPtr + 16), _MM_HINT_NTA); [[fallthrough]];
        case 4:  _mm_prefetch(reinterpret_cast<const char*>(srcPtr + 12), _MM_HINT_NTA); [[fallthrough]];
        case 3:  _mm_prefetch(reinterpret_cast<const char*>(srcPtr + 8), _MM_HINT_NTA); [[fallthrough]];
        case 2:  _mm_prefetch(reinterpret_cast<const char*>(srcPtr + 4), _MM_HINT_NTA); [[fallthrough]];
        case 1:  _mm_prefetch(reinterpret_cast<const char*>(srcPtr + 0), _MM_HINT_NTA);
            for (size_t i = cacheLines; i > 0; --i)
            {
                if (i >= 10)
                    _mm_prefetch(reinterpret_cast<const char*>(srcPtr + 40), _MM_HINT_NTA);

                _mm_stream_si128(destPtr + 0, _mm_load_si128(srcPtr + 0));
                _mm_stream_si128(destPtr + 1, _mm_load_si128(srcPtr + 1));
                _mm_stream_si128(destPtr + 2, _mm_load_si128(srcPtr + 2));
                _mm_stream_si128(destPtr + 3, _mm_load_si128(srcPtr + 3));

                destPtr += 4;
                srcPtr += 4;
            }
            break;
        case 0:
            break;
        }

        switch (numQuadwords & 3)
        {
        case 3: _mm_stream_si128(destPtr + 2, _mm_load_si128(srcPtr + 2)); [[fallthrough]];
        case 2: _mm_stream_si128(destPtr + 1, _mm_load_si128(srcPtr + 1)); [[fallthrough]];
        case 1: _mm_stream_si128(destPtr + 0, _mm_load_si128(srcPtr + 0)); [[fallthrough]];
        default: break;
        }

        _mm_sfence();
#else
        if (numQuadwords > 0)
            std::memcpy(dst, src, numQuadwords * 16);
#endif
    }

    inline void MemFillNonTemporal(void* __restrict dst, DirectX::FXMVECTOR fillVector, size_t numQuadwords)
    {
#if defined(_M_X64) || defined(_M_AMD64)
        const __m128i source = _mm_castps_si128(fillVector);
        __m128i* __restrict destPtr = reinterpret_cast<__m128i* __restrict>(dst);

        switch (((size_t)destPtr >> 4) & 3)
        {
        case 1: _mm_stream_si128(destPtr++, source); --numQuadwords; [[fallthrough]];
        case 2: _mm_stream_si128(destPtr++, source); --numQuadwords; [[fallthrough]];
        case 3: _mm_stream_si128(destPtr++, source); --numQuadwords; [[fallthrough]];
        default: break;
        }

        size_t wholeCacheLines = numQuadwords >> 2;
        while (wholeCacheLines--)
        {
            _mm_stream_si128(destPtr++, source);
            _mm_stream_si128(destPtr++, source);
            _mm_stream_si128(destPtr++, source);
            _mm_stream_si128(destPtr++, source);
        }

        switch (numQuadwords & 3)
        {
        case 3: _mm_stream_si128(destPtr++, source); [[fallthrough]];
        case 2: _mm_stream_si128(destPtr++, source); [[fallthrough]];
        case 1: _mm_stream_si128(destPtr++, source); [[fallthrough]];
        default: break;
        }

        _mm_sfence();
#else
        DirectX::XMFLOAT4A* __restrict destPtr = reinterpret_cast<DirectX::XMFLOAT4A* __restrict>(dst);
        DirectX::XMFLOAT4A packed{};
        DirectX::XMStoreFloat4A(&packed, fillVector);
        for (size_t i = 0; i < numQuadwords; ++i)
            destPtr[i] = packed;
#endif
    }

    inline float HalfToFloat(uint32_t bits)
    {
        return DirectX::PackedVector::XMConvertHalfToFloat(static_cast<DirectX::PackedVector::HALF>(bits & 0xFFFFu));
    }

    inline uint16_t FloatToHalf(float value)
    {
        return static_cast<uint16_t>(DirectX::PackedVector::XMConvertFloatToHalf(value));
    }

    inline size_t Crc32Hash(const uint32_t* begin, const uint32_t* end, size_t hash)
    {
#if defined(_M_X64) || defined(_M_AMD64)
        const uint64_t* iter64 = reinterpret_cast<const uint64_t*>((reinterpret_cast<size_t>(begin) + 7) & ~size_t(7));
        const uint64_t* const end64 = reinterpret_cast<const uint64_t*>(reinterpret_cast<size_t>(end) & ~size_t(7));

        if (reinterpret_cast<const uint32_t*>(iter64) > begin)
            hash = _mm_crc32_u32(static_cast<uint32_t>(hash), *begin);

        while (iter64 < end64)
            hash = _mm_crc32_u64(static_cast<uint64_t>(hash), *iter64++);

        if (reinterpret_cast<const uint32_t*>(iter64) < end)
            hash = _mm_crc32_u32(static_cast<uint32_t>(hash), *reinterpret_cast<const uint32_t*>(iter64));
#elif defined(_M_ARM64) && defined(__ARM_FEATURE_CRC32)
        for (const uint32_t* iter = begin; iter < end; ++iter)
            hash = __crc32w(static_cast<uint32_t>(hash), *iter);
#else
        for (const uint32_t* iter = begin; iter < end; ++iter)
            hash = 16777619U * hash ^ *iter;
#endif
        return hash;
    }

    inline uint32_t BitScanForward32(uint32_t mask)
    {
        return mask == 0u ? 32u : static_cast<uint32_t>(std::countr_zero(mask));
    }

    inline uint32_t BitScanReverse32(uint32_t mask)
    {
        return mask == 0u ? 0u : static_cast<uint32_t>(std::bit_width(mask) - 1u);
    }
} // namespace SimdPlatform
