//
// Copyright (c) Microsoft. All rights reserved.
// This code is licensed under the MIT License (MIT).
// THIS CODE IS PROVIDED *AS IS* WITHOUT WARRANTY OF
// ANY KIND, EITHER EXPRESS OR IMPLIED, INCLUDING ANY
// IMPLIED WARRANTIES OF FITNESS FOR A PARTICULAR
// PURPOSE, MERCHANTABILITY, OR NON-INFRINGEMENT.
//
// Developed by Minigraph
//
// Author(s):  James Stanard
//             Chuck Walbourn (ATG)
//
// This code depends on DirectXTex
//

#include "TextureConvert.h"
#include "Utility.h"
#include "ProgressReporter.h"
#include "NyxVtContainer.h"
#include <d3d11.h>
#include "DirectXTex.h"
#include "zstd.h"
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <functional>
#include <mutex>
#include <fstream>
#include <sys/stat.h>

#pragma comment(lib, "d3d11.lib")

using namespace DirectX;

#define GetFlag(f) ((Flags & f) != 0)

namespace
{
    // Format and timestamps cannot identify DDS files made by the old converter,
    // which applied an extra sRGB encoding to color PNGs without metadata.
    constexpr uint32_t kTextureCacheMagic = 0x4354584e; // NXTC
    constexpr uint32_t kTextureCacheVersion = 1;

    bool IsHdrDxgiFormat(DXGI_FORMAT format)
    {
        switch (format)
        {
        case DXGI_FORMAT_BC6H_TYPELESS:
        case DXGI_FORMAT_BC6H_UF16:
        case DXGI_FORMAT_BC6H_SF16:
        case DXGI_FORMAT_R32G32B32A32_FLOAT:
        case DXGI_FORMAT_R32G32B32_FLOAT:
        case DXGI_FORMAT_R16G16B16A16_FLOAT:
        case DXGI_FORMAT_R11G11B10_FLOAT:
        case DXGI_FORMAT_R9G9B9E5_SHAREDEXP:
        case DXGI_FORMAT_R32G32_FLOAT:
        case DXGI_FORMAT_R16G16_FLOAT:
        case DXGI_FORMAT_R32_FLOAT:
        case DXGI_FORMAT_R16_FLOAT:
            return true;
        default:
            return false;
        }
    }

    uint8_t MapKtxSwizzleChar(char c, uint8_t r, uint8_t g, uint8_t b, uint8_t a)
    {
        switch (c)
        {
        case 'r':
        case 'R':
            return r;
        case 'g':
        case 'G':
            return g;
        case 'b':
        case 'B':
            return b;
        case 'a':
        case 'A':
            return a;
        case '0':
            return 0u;
        case '1':
            return 255u;
        default:
            return 0u;
        }
    }

    DXGI_FORMAT MapVkFormatToDxgi(uint32_t vkFormat)
    {
        switch (vkFormat)
        {
        case 37:  return DXGI_FORMAT_R8G8B8A8_UNORM;
        case 43:  return DXGI_FORMAT_R8G8B8A8_UNORM_SRGB;
        case 97:  return DXGI_FORMAT_R16G16B16A16_FLOAT;
        case 109: return DXGI_FORMAT_R32G32B32A32_FLOAT;
        case 131: return DXGI_FORMAT_BC1_UNORM;
        case 132: return DXGI_FORMAT_BC1_UNORM_SRGB;
        case 133: return DXGI_FORMAT_BC1_UNORM;
        case 134: return DXGI_FORMAT_BC1_UNORM_SRGB;
        case 135: return DXGI_FORMAT_BC2_UNORM;
        case 136: return DXGI_FORMAT_BC2_UNORM_SRGB;
        case 137: return DXGI_FORMAT_BC3_UNORM;
        case 138: return DXGI_FORMAT_BC3_UNORM_SRGB;
        case 139: return DXGI_FORMAT_BC4_UNORM;
        case 140: return DXGI_FORMAT_BC4_SNORM;
        case 141: return DXGI_FORMAT_BC5_UNORM;
        case 142: return DXGI_FORMAT_BC5_SNORM;
        case 143: return DXGI_FORMAT_BC6H_UF16;
        case 144: return DXGI_FORMAT_BC6H_SF16;
        case 145: return DXGI_FORMAT_BC7_UNORM;
        case 146: return DXGI_FORMAT_BC7_UNORM_SRGB;
        default:  return DXGI_FORMAT_UNKNOWN;
        }
    }

    HRESULT LoadFromKtx2File(
        const std::wstring& filePath,
        uint32_t maxDim,
        bool bInterpretAsSRGB,
        TexMetadata* outInfo,
        ScratchImage& outImage)
    {
        std::ifstream ifs(std::filesystem::path(filePath), std::ios::binary);
        if (!ifs.is_open())
            return HRESULT_FROM_WIN32(ERROR_FILE_NOT_FOUND);

        static constexpr uint8_t kKtx2Magic[12] = {
            0xAB, 'K', 'T', 'X', ' ', '2', '0', 0xBB, '\r', '\n', 0x1A, '\n'
        };

#pragma pack(push, 1)
        struct Ktx2Header
        {
            uint8_t  Identifier[12];
            uint32_t VkFormat;
            uint32_t TypeSize;
            uint32_t PixelWidth;
            uint32_t PixelHeight;
            uint32_t PixelDepth;
            uint32_t LayerCount;
            uint32_t FaceCount;
            uint32_t LevelCount;
            uint32_t SupercompressionScheme;
            uint32_t DfdByteOffset;
            uint32_t DfdByteLength;
            uint32_t KvdByteOffset;
            uint32_t KvdByteLength;
            uint64_t SgdByteOffset;
            uint64_t SgdByteLength;
        };
        struct Ktx2Level
        {
            uint64_t ByteOffset;
            uint64_t ByteLength;
            uint64_t UncompressedByteLength;
        };
#pragma pack(pop)
        static_assert(sizeof(Ktx2Header) == 80, "KTX2 header must be 80 bytes");
        static_assert(sizeof(Ktx2Level) == 24, "KTX2 level entry must be 24 bytes");

        Ktx2Header hdr = {};
        ifs.read(reinterpret_cast<char*>(&hdr), sizeof(hdr));
        if (!ifs.good() || std::memcmp(hdr.Identifier, kKtx2Magic, sizeof(kKtx2Magic)) != 0)
        {
            Utility::Printf("Invalid KTX2 header: \"%ws\".\n", filePath.c_str());
            return E_FAIL;
        }

        if (hdr.PixelWidth == 0u || hdr.PixelHeight == 0u ||
            hdr.PixelDepth > 1u || hdr.LayerCount > 1u || hdr.FaceCount > 1u)
        {
            Utility::Printf("Unsupported KTX2 dimensions/layers/faces (%ux%ux%u layers=%u faces=%u): \"%ws\".\n",
                hdr.PixelWidth, hdr.PixelHeight, hdr.PixelDepth, hdr.LayerCount, hdr.FaceCount, filePath.c_str());
            return E_NOTIMPL;
        }

        if (hdr.SupercompressionScheme != 0u && hdr.SupercompressionScheme != 2u)
        {
            Utility::Printf("Unsupported KTX2 supercompressionScheme=%u (only None=0/Zstd=2 supported): \"%ws\".\n",
                hdr.SupercompressionScheme, filePath.c_str());
            return E_NOTIMPL;
        }

        const DXGI_FORMAT dxgiFmt = MapVkFormatToDxgi(hdr.VkFormat);
        if (dxgiFmt == DXGI_FORMAT_UNKNOWN)
        {
            Utility::Printf("Unsupported KTX2 vkFormat=%u: \"%ws\".\n", hdr.VkFormat, filePath.c_str());
            return E_NOTIMPL;
        }

        const uint32_t mipCount = std::max(1u, hdr.LevelCount);
        std::vector<Ktx2Level> levels(mipCount);
        ifs.read(reinterpret_cast<char*>(levels.data()), static_cast<std::streamsize>(mipCount * sizeof(Ktx2Level)));
        if (!ifs.good())
            return E_FAIL;

        // Parse optional KTXswizzle metadata from key/value data section.
        bool hasSwizzle = false;
        char swizzle[4] = { 'r', 'g', 'b', 'a' };
        if (hdr.KvdByteLength > 0u && hdr.KvdByteLength < (16u * 1024u * 1024u))
        {
            std::vector<uint8_t> kvd(hdr.KvdByteLength);
            ifs.seekg(static_cast<std::streamoff>(hdr.KvdByteOffset), std::ios::beg);
            ifs.read(reinterpret_cast<char*>(kvd.data()), static_cast<std::streamsize>(hdr.KvdByteLength));
            if (ifs.good())
            {
                size_t cursor = 0u;
                while (cursor + 4u <= kvd.size())
                {
                    uint32_t kvLen = 0u;
                    std::memcpy(&kvLen, kvd.data() + cursor, 4u);
                    cursor += 4u;
                    if (kvLen == 0u || cursor + kvLen > kvd.size())
                        break;

                    const uint8_t* entry = kvd.data() + cursor;
                    const uint8_t* nul = static_cast<const uint8_t*>(std::memchr(entry, 0, kvLen));
                    if (nul != nullptr)
                    {
                        const size_t keyLen = static_cast<size_t>(nul - entry);
                        const size_t valLen = kvLen - keyLen - 1u;
                        if (keyLen == 10u && std::memcmp(entry, "KTXswizzle", 10u) == 0 && valLen >= 4u)
                        {
                            std::memcpy(swizzle, nul + 1u, 4u);
                            hasSwizzle = true;
                        }
                    }

                    cursor += (kvLen + 3u) & ~size_t(3u);
                }
            }
        }

        // Skip leading mips to honor maxDim without even reading oversized mip payloads from disk.
        uint32_t firstMip = 0u;
        while (maxDim > 0u && firstMip + 1u < mipCount &&
               (std::max(1u, hdr.PixelWidth >> firstMip) > maxDim ||
                std::max(1u, hdr.PixelHeight >> firstMip) > maxDim))
        {
            ++firstMip;
        }

        const size_t outW = std::max(1u, hdr.PixelWidth >> firstMip);
        const size_t outH = std::max(1u, hdr.PixelHeight >> firstMip);
        const size_t outMips = static_cast<size_t>(mipCount - firstMip);

        ScratchImage rawImg;
        HRESULT hr = rawImg.Initialize2D(dxgiFmt, outW, outH, 1, outMips);
        if (FAILED(hr))
            return hr;

        std::vector<uint8_t> compBuf;
        std::vector<uint8_t> rawBuf;
        for (size_t m = 0; m < outMips; ++m)
        {
            const Ktx2Level& lvl = levels[firstMip + m];
            if (lvl.ByteLength == 0u || lvl.UncompressedByteLength == 0u ||
                lvl.ByteLength > (512ull * 1024ull * 1024ull) ||
                lvl.UncompressedByteLength > (512ull * 1024ull * 1024ull))
            {
                return E_FAIL;
            }

            compBuf.resize(static_cast<size_t>(lvl.ByteLength));
            ifs.seekg(static_cast<std::streamoff>(lvl.ByteOffset), std::ios::beg);
            ifs.read(reinterpret_cast<char*>(compBuf.data()), static_cast<std::streamsize>(lvl.ByteLength));
            if (!ifs.good())
                return E_FAIL;

            const uint8_t* srcData = nullptr;
            size_t srcSize = 0u;
            if (hdr.SupercompressionScheme == 2u)
            {
                rawBuf.resize(static_cast<size_t>(lvl.UncompressedByteLength));
                const size_t decBytes = ZSTD_decompress(
                    rawBuf.data(),
                    rawBuf.size(),
                    compBuf.data(),
                    compBuf.size());
                if (ZSTD_isError(decBytes))
                {
                    Utility::Printf("ZSTD_decompress failed on \"%ws\" mip %zu: %s\n",
                        filePath.c_str(), firstMip + m, ZSTD_getErrorName(decBytes));
                    return E_FAIL;
                }
                srcData = rawBuf.data();
                srcSize = decBytes;
            }
            else
            {
                srcData = compBuf.data();
                srcSize = compBuf.size();
            }

            const Image* dstImg = rawImg.GetImage(m, 0, 0);
            if (dstImg == nullptr)
                return E_FAIL;

            size_t ktxRowPitch = 0u;
            size_t ktxSlicePitch = 0u;
            hr = ComputePitch(dxgiFmt, dstImg->width, dstImg->height, ktxRowPitch, ktxSlicePitch);
            if (FAILED(hr) || dstImg->rowPitch == 0u)
                return E_FAIL;

            const size_t rowCount = dstImg->slicePitch / dstImg->rowPitch;
            const size_t copyBytes = std::min(ktxRowPitch, dstImg->rowPitch);
            for (size_t row = 0; row < rowCount; ++row)
            {
                const size_t srcOff = row * ktxRowPitch;
                if (srcOff + copyBytes > srcSize)
                    return E_FAIL;
                std::memcpy(dstImg->pixels + row * dstImg->rowPitch, srcData + srcOff, copyBytes);
            }
        }

        const bool needNormalZ = (!hasSwizzle && dxgiFmt == DXGI_FORMAT_BC5_UNORM);
        if (hasSwizzle || needNormalZ)
        {
            ScratchImage rgbaImg;
            hr = Decompress(
                rawImg.GetImages(),
                rawImg.GetImageCount(),
                rawImg.GetMetadata(),
                DXGI_FORMAT_R8G8B8A8_UNORM,
                rgbaImg);
            if (FAILED(hr))
            {
                Utility::Printf("Failed decompressing KTX2 swizzled/normal texture \"%ws\" (%08X).\n",
                    filePath.c_str(), hr);
                return hr;
            }

            for (size_t m = 0; m < rgbaImg.GetImageCount(); ++m)
            {
                const Image* img = rgbaImg.GetImage(m, 0, 0);
                if (img == nullptr)
                    continue;
                for (size_t y = 0; y < img->height; ++y)
                {
                    uint8_t* row = img->pixels + y * img->rowPitch;
                    for (size_t x = 0; x < img->width; ++x)
                    {
                        uint8_t* px = row + x * 4u;
                        const uint8_t r = px[0];
                        const uint8_t g = px[1];
                        const uint8_t b = px[2];
                        const uint8_t a = px[3];
                        if (hasSwizzle)
                        {
                            px[0] = MapKtxSwizzleChar(swizzle[0], r, g, b, a);
                            px[1] = MapKtxSwizzleChar(swizzle[1], r, g, b, a);
                            px[2] = MapKtxSwizzleChar(swizzle[2], r, g, b, a);
                            px[3] = MapKtxSwizzleChar(swizzle[3], r, g, b, a);
                        }
                        else
                        {
                            const float nx = (static_cast<float>(r) / 255.0f) * 2.0f - 1.0f;
                            const float ny = (static_cast<float>(g) / 255.0f) * 2.0f - 1.0f;
                            const float nz = std::sqrt(std::max(0.0f, 1.0f - nx * nx - ny * ny));
                            px[2] = static_cast<uint8_t>(std::clamp(std::lround((nz * 0.5f + 0.5f) * 255.0f), 0l, 255l));
                            px[3] = 255u;
                        }
                    }
                }
            }
            outImage = std::move(rgbaImg);
        }
        else
        {
            if (!IsHdrDxgiFormat(dxgiFmt))
            {
                const DXGI_FORMAT interpreted = bInterpretAsSRGB ? MakeSRGB(dxgiFmt) : MakeLinear(dxgiFmt);
                if (interpreted != dxgiFmt)
                    rawImg.OverrideFormat(interpreted);
            }
            outImage = std::move(rawImg);
        }

        if (outInfo != nullptr)
            *outInfo = outImage.GetMetadata();
        return S_OK;
    }

    bool IsTextureCacheCurrent(const std::wstring& ddsFile, uint32_t flags)
    {
        uint32_t stamp[3] = {};
        std::ifstream file(ddsFile + L".nyxcache", std::ios::binary);
        return file.read(reinterpret_cast<char*>(stamp), sizeof(stamp)) &&
            stamp[0] == kTextureCacheMagic && stamp[1] == kTextureCacheVersion && stamp[2] == flags;
    }

    DXGI_FORMAT GetOutputFormat(uint32_t flags, bool isHDR, size_t width, size_t height)
    {
        const bool compressed = (flags & (kDefaultBC | kQualityBC)) != 0 &&
            width % 4 == 0 && height % 4 == 0;
        if (isHDR)
        {
            if (compressed)
                return DXGI_FORMAT_BC6H_UF16;
            return (flags & kFloat32HDR) != 0 ? DXGI_FORMAT_R32G32B32A32_FLOAT : DXGI_FORMAT_R9G9B9E5_SHAREDEXP;
        }

        const bool srgb = (flags & kSRGB) != 0;
        if (!compressed)
            return srgb ? DXGI_FORMAT_R8G8B8A8_UNORM_SRGB : DXGI_FORMAT_R8G8B8A8_UNORM;
        if ((flags & kQualityBC) != 0)
            return srgb ? DXGI_FORMAT_BC7_UNORM_SRGB : DXGI_FORMAT_BC7_UNORM;
        if ((flags & kPreserveAlpha) != 0)
            return srgb ? DXGI_FORMAT_BC3_UNORM_SRGB : DXGI_FORMAT_BC3_UNORM;
        return srgb ? DXGI_FORMAT_BC1_UNORM_SRGB : DXGI_FORMAT_BC1_UNORM;
    }

    size_t GetFullMipCount(size_t width, size_t height)
    {
        size_t count = 1;
        for (size_t dim = std::max(width, height); dim > 1; dim >>= 1)
            ++count;
        return count;
    }

    enum class BcEncodeBackend : uint8_t
    {
        Cpu = 0,
        Gpu = 1,
        FastRepack = 2
    };

    const char* BcEncodeBackendName(BcEncodeBackend backend)
    {
        switch (backend)
        {
        case BcEncodeBackend::Gpu:        return "GPU";
        case BcEncodeBackend::FastRepack: return "Repack";
        default:                          return "CPU";
        }
    }

    const char* BcEncoderModeName(TextureBcEncoderMode mode)
    {
        switch (mode)
        {
        case TextureBcEncoderMode::GpuOnly: return "gpu";
        case TextureBcEncoderMode::CpuOnly: return "cpu";
        default:                            return "auto";
        }
    }

    const char* BcQualityName(TextureBcQuality q)
    {
        switch (q)
        {
        case TextureBcQuality::Fast:    return "fast";
        case TextureBcQuality::High:    return "high";
        default:                        return "default";
        }
    }

    std::mutex g_CompressPolicyMutex;
    TextureCompressPolicy g_CompressPolicy;

    bool IsBc6hOrBc7Format(DXGI_FORMAT format)
    {
        return format == DXGI_FORMAT_BC7_UNORM || format == DXGI_FORMAT_BC7_UNORM_SRGB ||
            format == DXGI_FORMAT_BC6H_UF16 || format == DXGI_FORMAT_BC6H_SF16;
    }

    bool IsBc7Format(DXGI_FORMAT format)
    {
        return format == DXGI_FORMAT_BC7_UNORM || format == DXGI_FORMAT_BC7_UNORM_SRGB;
    }

    TEX_COMPRESS_FLAGS BuildGpuCompressFlags(DXGI_FORMAT format, TextureBcQuality quality)
    {
        uint32_t flags = TEX_COMPRESS_DEFAULT;
        if (IsBc7Format(format) && quality == TextureBcQuality::Fast)
            flags |= TEX_COMPRESS_BC7_QUICK;
        return static_cast<TEX_COMPRESS_FLAGS>(flags);
    }

    TEX_COMPRESS_FLAGS BuildCpuCompressFlags(DXGI_FORMAT format, TextureBcQuality quality)
    {
        uint32_t flags = TEX_COMPRESS_PARALLEL;
        if (IsBc7Format(format) && quality == TextureBcQuality::Fast)
            flags |= TEX_COMPRESS_BC7_QUICK;
        return static_cast<TEX_COMPRESS_FLAGS>(flags);
    }

    size_t GetBytesPerPixel(DXGI_FORMAT format)
    {
        return BitsPerPixel(format) / 8u;
    }

    struct GpuBcEncoderState
    {
        std::mutex Mutex;
        Microsoft::WRL::ComPtr<ID3D11Device> Device;
        Microsoft::WRL::ComPtr<ID3D11DeviceContext> Context;
        uint32_t ActiveTileChunkDim = 512u;
        uint32_t FailureCount = 0u;
        bool InitAttempted = false;
        bool CircuitBroken = false;
        bool LoggedGpuUnavailable = false;
        bool LoggedCircuitBreak = false;

        void EnsureInitialized(uint32_t requestedChunkDim, Utility::ProgressReporter* progress)
        {
            const uint32_t clampedChunk = std::clamp((requestedChunkDim + 3u) & ~3u, 128u, 1024u);
            if (FailureCount == 0u)
                ActiveTileChunkDim = clampedChunk;

            if (CircuitBroken || Device)
                return;

            InitAttempted = true;
            const D3D_FEATURE_LEVEL levels[] = { D3D_FEATURE_LEVEL_11_0 };
            const HRESULT hr = D3D11CreateDevice(
                nullptr,
                D3D_DRIVER_TYPE_HARDWARE,
                nullptr,
                0,
                levels,
                _countof(levels),
                D3D11_SDK_VERSION,
                Device.GetAddressOf(),
                nullptr,
                Context.GetAddressOf());
            if (FAILED(hr) || !Device || !Context)
            {
                Device.Reset();
                Context.Reset();
                CircuitBroken = true;
                if (!LoggedGpuUnavailable)
                {
                    LoggedGpuUnavailable = true;
                    char msg[160];
                    std::snprintf(msg, sizeof(msg),
                        "[TextureConvert] GPU BC6H/BC7 encoder unavailable (hr=0x%08X); using parallel CPU.",
                        static_cast<unsigned>(hr));
                    if (progress != nullptr)
                        progress->LogMessage(msg);
                    else
                        Utility::Printf("%s\n", msg);
                }
            }
        }
    };

    GpuBcEncoderState g_GpuBcEncoder;

    HRESULT CompressImageGpuChunked(
        const ScratchImage& source,
        DXGI_FORMAT format,
        TextureBcQuality quality,
        uint32_t chunkDim,
        const char* texLabel,
        const std::function<void(uint32_t tileDone, uint32_t tileTotal)>& onTileProgress,
        ScratchImage& result)
    {
        if (!g_GpuBcEncoder.Device || !g_GpuBcEncoder.Context)
            return E_FAIL;

        const TexMetadata& meta = source.GetMetadata();
        const TEX_COMPRESS_FLAGS gpuFlags = BuildGpuCompressFlags(format, quality);

        if (meta.width <= chunkDim && meta.height <= chunkDim)
        {
            const HRESULT hr = Compress(
                g_GpuBcEncoder.Device.Get(),
                source.GetImages(),
                source.GetImageCount(),
                meta,
                format,
                gpuFlags,
                TEX_ALPHA_WEIGHT_DEFAULT,
                result);
            g_GpuBcEncoder.Context->Flush();
            return hr;
        }

        HRESULT hr = result.Initialize2D(format, meta.width, meta.height, 1, meta.mipLevels);
        if (FAILED(hr))
            return hr;

        uint32_t totalTiles = 0u;
        for (size_t m = 0; m < meta.mipLevels; ++m)
        {
            const Image* img = source.GetImage(m, 0, 0);
            if (img == nullptr)
                return E_FAIL;
            if (img->width <= chunkDim && img->height <= chunkDim)
            {
                ++totalTiles;
                break; // Tail mip chain compressed in one call
            }
            const uint32_t txCount = static_cast<uint32_t>((img->width + chunkDim - 1u) / chunkDim);
            const uint32_t tyCount = static_cast<uint32_t>((img->height + chunkDim - 1u) / chunkDim);
            totalTiles += txCount * tyCount;
        }

        uint32_t doneTiles = 0u;
        const size_t pixelBytes = std::max<size_t>(1u, GetBytesPerPixel(meta.format));

        for (size_t m = 0; m < meta.mipLevels; ++m)
        {
            const Image* srcImg = source.GetImage(m, 0, 0);
            const Image* dstImg = result.GetImage(m, 0, 0);
            if (srcImg == nullptr || dstImg == nullptr)
                return E_FAIL;

            if (srcImg->width <= chunkDim && srcImg->height <= chunkDim)
            {
                TexMetadata tailMeta = meta;
                tailMeta.width = srcImg->width;
                tailMeta.height = srcImg->height;
                tailMeta.mipLevels = meta.mipLevels - m;

                ScratchImage tailCompressed;
                hr = Compress(
                    g_GpuBcEncoder.Device.Get(),
                    source.GetImages() + m,
                    tailMeta.mipLevels,
                    tailMeta,
                    format,
                    gpuFlags,
                    TEX_ALPHA_WEIGHT_DEFAULT,
                    tailCompressed);
                g_GpuBcEncoder.Context->Flush();
                if (FAILED(hr))
                    return hr;

                for (size_t tm = 0; tm < tailMeta.mipLevels; ++tm)
                {
                    const Image* srcTail = tailCompressed.GetImage(tm, 0, 0);
                    const Image* dstTail = result.GetImage(m + tm, 0, 0);
                    if (srcTail == nullptr || dstTail == nullptr)
                        return E_FAIL;
                    const size_t copyRows = std::min(srcTail->slicePitch / srcTail->rowPitch,
                        dstTail->slicePitch / dstTail->rowPitch);
                    const size_t copyBytes = std::min(srcTail->rowPitch, dstTail->rowPitch);
                    for (size_t r = 0; r < copyRows; ++r)
                    {
                        std::memcpy(
                            dstTail->pixels + r * dstTail->rowPitch,
                            srcTail->pixels + r * srcTail->rowPitch,
                            copyBytes);
                    }
                }
                ++doneTiles;
                if (onTileProgress)
                    onTileProgress(doneTiles, totalTiles);
                break;
            }

            const size_t blockStrideBytes = 16u; // BC6H / BC7 are always 16 bytes per 4x4 block.
            for (size_t ty = 0; ty < srcImg->height; ty += chunkDim)
            {
                const size_t tileH = std::min<size_t>(chunkDim, srcImg->height - ty);
                const size_t paddedH = (tileH + 3u) & ~size_t(3u);

                for (size_t tx = 0; tx < srcImg->width; tx += chunkDim)
                {
                    const size_t tileW = std::min<size_t>(chunkDim, srcImg->width - tx);
                    const size_t paddedW = (tileW + 3u) & ~size_t(3u);

                    ScratchImage tileSrc;
                    hr = tileSrc.Initialize2D(srcImg->format, paddedW, paddedH, 1, 1);
                    if (FAILED(hr))
                        return hr;

                    const Image* tileImg = tileSrc.GetImage(0, 0, 0);
                    if (tileImg == nullptr)
                        return E_FAIL;

                    for (size_t y = 0; y < paddedH; ++y)
                    {
                        const size_t srcY = ty + std::min(y, tileH - 1u);
                        const uint8_t* srcRow = srcImg->pixels + srcY * srcImg->rowPitch + tx * pixelBytes;
                        uint8_t* dstRow = tileImg->pixels + y * tileImg->rowPitch;
                        std::memcpy(dstRow, srcRow, tileW * pixelBytes);
                        if (paddedW > tileW)
                        {
                            const uint8_t* edgePx = srcRow + (tileW - 1u) * pixelBytes;
                            for (size_t x = tileW; x < paddedW; ++x)
                                std::memcpy(dstRow + x * pixelBytes, edgePx, pixelBytes);
                        }
                    }

                    ScratchImage tileCompressed;
                    hr = Compress(
                        g_GpuBcEncoder.Device.Get(),
                        tileSrc.GetImages(),
                        tileSrc.GetImageCount(),
                        tileSrc.GetMetadata(),
                        format,
                        gpuFlags,
                        TEX_ALPHA_WEIGHT_DEFAULT,
                        tileCompressed);
                    g_GpuBcEncoder.Context->Flush();
                    if (FAILED(hr))
                        return hr;

                    const Image* bcTile = tileCompressed.GetImage(0, 0, 0);
                    if (bcTile == nullptr)
                        return E_FAIL;

                    const size_t blockOffsetX = tx / 4u;
                    const size_t blockOffsetY = ty / 4u;
                    const size_t tileBlockRows = paddedH / 4u;
                    const size_t tileBlockCols = paddedW / 4u;
                    const size_t copyRowBytes = std::min(bcTile->rowPitch, tileBlockCols * blockStrideBytes);

                    for (size_t by = 0; by < tileBlockRows; ++by)
                    {
                        uint8_t* dstRow = dstImg->pixels + (blockOffsetY + by) * dstImg->rowPitch +
                            blockOffsetX * blockStrideBytes;
                        const uint8_t* srcBlockRow = bcTile->pixels + by * bcTile->rowPitch;
                        std::memcpy(dstRow, srcBlockRow, copyRowBytes);
                    }

                    ++doneTiles;
                    if (onTileProgress)
                        onTileProgress(doneTiles, totalTiles);
                }
            }
        }

        (void)texLabel;
        return S_OK;
    }

    HRESULT CompressTexture(
        const ScratchImage& source,
        DXGI_FORMAT format,
        ScratchImage& result,
        const char* texLabel = nullptr,
        Utility::ProgressReporter* progress = nullptr,
        BcEncodeBackend* outBackend = nullptr,
        const std::function<void(uint32_t tileDone, uint32_t tileTotal)>& onTileProgress = nullptr)
    {
        const TextureCompressPolicy policy = GetTextureCompressPolicy();

        if (IsBc6hOrBc7Format(format) && policy.EncoderMode != TextureBcEncoderMode::CpuOnly)
        {
            std::lock_guard<std::mutex> lock(g_GpuBcEncoder.Mutex);
            g_GpuBcEncoder.EnsureInitialized(policy.GpuTileChunkDim, progress);

            if (!g_GpuBcEncoder.CircuitBroken && g_GpuBcEncoder.Device && g_GpuBcEncoder.Context)
            {
                const HRESULT hr = CompressImageGpuChunked(
                    source,
                    format,
                    policy.Quality,
                    g_GpuBcEncoder.ActiveTileChunkDim,
                    texLabel,
                    onTileProgress,
                    result);
                if (SUCCEEDED(hr))
                {
                    if (outBackend != nullptr)
                        *outBackend = BcEncodeBackend::Gpu;
                    return hr;
                }

                const HRESULT reason = g_GpuBcEncoder.Device
                    ? g_GpuBcEncoder.Device->GetDeviceRemovedReason()
                    : hr;
                const TexMetadata& meta = source.GetMetadata();

                char errMsg[320];
                std::snprintf(
                    errMsg,
                    sizeof(errMsg),
                    "[TextureConvert] GPU BC failed (hr=0x%08X, reason=0x%08X) on %s (%zux%zu, chunk=%u); falling back to parallel CPU.",
                    static_cast<unsigned>(hr),
                    static_cast<unsigned>(reason),
                    (texLabel != nullptr && texLabel[0] != '\0') ? texLabel : "<texture>",
                    meta.width,
                    meta.height,
                    g_GpuBcEncoder.ActiveTileChunkDim);
                if (progress != nullptr)
                    progress->LogMessage(errMsg);
                else
                    Utility::Printf("%s\n", errMsg);

                if (hr == DXGI_ERROR_DEVICE_REMOVED || hr == DXGI_ERROR_DEVICE_RESET || FAILED(reason))
                {
                    g_GpuBcEncoder.Context.Reset();
                    g_GpuBcEncoder.Device.Reset();
                    ++g_GpuBcEncoder.FailureCount;

                    if (g_GpuBcEncoder.FailureCount == 1u && g_GpuBcEncoder.ActiveTileChunkDim > 256u)
                    {
                        g_GpuBcEncoder.ActiveTileChunkDim = 256u;
                        char retryMsg[192];
                        std::snprintf(
                            retryMsg,
                            sizeof(retryMsg),
                            "[TextureConvert] Halving GPU tile chunk to %ux%u and resetting D3D11 encoder for 1 retry.",
                            g_GpuBcEncoder.ActiveTileChunkDim,
                            g_GpuBcEncoder.ActiveTileChunkDim);
                        if (progress != nullptr)
                            progress->LogMessage(retryMsg);
                        else
                            Utility::Printf("%s\n", retryMsg);
                    }
                    else
                    {
                        g_GpuBcEncoder.CircuitBroken = true;
                        if (!g_GpuBcEncoder.LoggedCircuitBreak)
                        {
                            g_GpuBcEncoder.LoggedCircuitBreak = true;
                            const char* cbMsg = "[TextureConvert] GPU BC circuit breaker tripped; remaining textures will use parallel CPU.";
                            if (progress != nullptr)
                                progress->LogMessage(cbMsg);
                            else
                                Utility::Printf("%s\n", cbMsg);
                        }
                    }
                }
            }
        }

        if (outBackend != nullptr)
            *outBackend = BcEncodeBackend::Cpu;
        const TEX_COMPRESS_FLAGS cpuFlags = BuildCpuCompressFlags(format, policy.Quality);
        return Compress(source.GetImages(), source.GetImageCount(), source.GetMetadata(),
            format, cpuFlags, TEX_THRESHOLD_DEFAULT, result);
    }
}

bool CompileTextureOnDemand(const std::wstring& originalFile, uint32_t flags, uint32_t maxDim)
{
    if (Utility::ToLower(Utility::GetFileExtension(originalFile)) == L"dds")
    {
        struct _stat64 sourceStat;
        return _wstat64(originalFile.c_str(), &sourceStat) == 0;
    }
    std::wstring ddsFile = Utility::RemoveExtension(originalFile) + L".dds";

    struct _stat64 ddsFileStat, srcFileStat;

    bool srcFileMissing = _wstat64(originalFile.c_str(), &srcFileStat) == -1;
    bool ddsFileMissing = _wstat64(ddsFile.c_str(), &ddsFileStat) == -1;

    if (srcFileMissing && ddsFileMissing)
    {
        Utility::Printf("Texture %ws is missing.\n", Utility::RemoveBasePath(originalFile).c_str());
        return false;
    }

    if (srcFileMissing)
        return !ddsFileMissing; // Packaged content may contain only the precompiled DDS.

    bool incompatible = false;
    if (!ddsFileMissing)
    {
        TexMetadata cachedMetadata = {};
        const std::wstring ext = Utility::ToLower(Utility::GetFileExtension(originalFile));
        const bool isHDR = ext == L"hdr" || ext == L"exr";
        incompatible = !IsTextureCacheCurrent(ddsFile, flags) ||
            FAILED(GetMetadataFromDDSFile(ddsFile.c_str(), DDS_FLAGS_NONE, cachedMetadata)) ||
            cachedMetadata.format != GetOutputFormat(flags, isHDR, cachedMetadata.width, cachedMetadata.height) ||
            cachedMetadata.mipLevels != GetFullMipCount(cachedMetadata.width, cachedMetadata.height);
    }
    if (ddsFileMissing || ddsFileStat.st_mtime < srcFileStat.st_mtime || incompatible)
    {
        Utility::Printf("DDS texture %ws missing, stale, or conversion policy changed. Rebuilding.\n", Utility::RemoveBasePath(originalFile).c_str());
        return ConvertToDDS(originalFile, flags, maxDim);
    }
    return true;
}

bool ConvertToDDS( const std::wstring& filePath, uint32_t Flags, uint32_t maxDim )
{
    bool bInterpretAsSRGB =	GetFlag(kSRGB);
    bool bPreserveAlpha =	GetFlag(kPreserveAlpha);
    bool bContainsNormals = GetFlag(kNormalMap);
    bool bBumpMap =			GetFlag(kBumpToNormal);
    bool bBlockCompress = GetFlag(kDefaultBC) || GetFlag(kQualityBC);
    bool bFlipImage =       GetFlag(kFlipVertical);
    bool bFloat32HDR = GetFlag(kFloat32HDR);

    // Can't be both
	ASSERT(!bInterpretAsSRGB || !bContainsNormals, "Texture cannot be both sRGB and NormalMap: %ws\n", filePath.c_str());
	ASSERT(!bPreserveAlpha || !bContainsNormals, "Texture cannot be both Alpha and NormalMap: %ws\n", filePath.c_str());

    Utility::Printf( "Converting file \"%ws\" to DDS.\n", filePath.c_str() );

    // Get extension as utf8 (ascii)
    std::wstring ext = Utility::ToLower(Utility::GetFileExtension(filePath));

    // Load texture image
    TexMetadata info;
    std::unique_ptr<ScratchImage> image(new ScratchImage);

    bool isHDR = false;
    if ( ext == L"dds" )
    {
        // TODO:  It might be desired to compress or recompress existing DDS files
        //Utility::Printf("Ignoring existing DDS \"%ws\".\n", filePath.c_str());
        //return false;

        HRESULT hr = LoadFromDDSFile( filePath.c_str(), DDS_FLAGS_NONE, &info, *image );
        if (FAILED(hr))
        {
            Utility::Printf( "Could not load texture \"%ws\" (DDS: %08X).\n", filePath.c_str(), hr );
            return false;
        }
    }
    else if ( ext == L"tga" )
    {
        HRESULT hr = LoadFromTGAFile( filePath.c_str(), &info, *image );
        if (FAILED(hr))
        {
            Utility::Printf( "Could not load texture \"%ws\" (TGA: %08X).\n", filePath.c_str(), hr );
            return false;
        }
    }
    else if ( ext == L"hdr" )
    {
        isHDR = true;
        HRESULT hr = LoadFromHDRFile( filePath.c_str(), &info, *image );
        if (FAILED(hr))
        {
            Utility::Printf( "Could not load texture \"%ws\" (HDR: %08X).\n", filePath.c_str(), hr );
            return false;
        }
    }
    else if ( ext == L"exr" )
    {
#ifdef USE_OPENEXR
        isHDR = true;
        HRESULT hr = LoadFromEXRFile(filePath.c_str(), &info, *image);
        if (FAILED(hr))
        {
            Utility::Printf("Could not load texture \"%ws\" (EXR: %08X).\n", filePath.c_str(), hr);
            return false;
        }
#else
        Utility::Printf("OpenEXR not supported for this build of the content exporter\n");
        return false;
#endif
    }
    else if ( ext == L"ktx2" )
    {
        const uint32_t effectiveMaxDim = (maxDim > 0u) ? maxDim : GetTextureCompressPolicy().MaxTextureDim;
        HRESULT hr = LoadFromKtx2File( filePath, effectiveMaxDim, bInterpretAsSRGB, &info, *image );
        if (FAILED(hr))
        {
            Utility::Printf( "Could not load texture \"%ws\" (KTX2: %08X).\n", filePath.c_str(), hr );
            return false;
        }
        isHDR = IsHdrDxgiFormat(info.format);
    }
    else
    {
        // The material slot determines color space, regardless of PNG metadata.
        // FORCE_SRGB is a WIC *save* flag, not a load-time interpretation flag.
        // Ignore embedded metadata and apply the material slot's interpretation below.
        const WIC_FLAGS wicFlags = WIC_FLAGS_IGNORE_SRGB;

        HRESULT hr = LoadFromWICFile( filePath.c_str(), wicFlags, &info, *image );
        if (FAILED(hr))
        {
            Utility::Printf( "Could not load texture \"%ws\" (WIC: %08X).\n", filePath.c_str(), hr );
            return false;
        }
    }

    if (!isHDR && ext != L"dds" && ext != L"ktx2")
    {
        // These are already encoded color samples (or raw data samples). Retag
        // without changing the bytes before Convert/GenerateMipMaps; converting
        // UNORM -> UNORM_SRGB directly would encode the color a second time.
        const DXGI_FORMAT interpretedFormat = bInterpretAsSRGB ? MakeSRGB(info.format) : MakeLinear(info.format);
        if (interpretedFormat != info.format && !image->OverrideFormat(interpretedFormat))
        {
            Utility::Printf("Could not interpret texture color space: %ws\n", filePath.c_str());
            return false;
        }
        info.format = image->GetMetadata().format;
    }

    if ( info.width > 16384 || info.height > 16384 )
    {
        Utility::Printf("Texture size (%Iu,%Iu) too large for feature level 11.0 or later (16384) \"%ws\".\n",
            info.width, info.height, filePath.c_str());
        return false;
    }

    if (bFlipImage)
    {
        std::unique_ptr<ScratchImage> timage(new ScratchImage);

        HRESULT hr = FlipRotate( image->GetImages()[0], TEX_FR_FLIP_VERTICAL, *timage );

        if (FAILED(hr))
        {
            Utility::Printf( "Could not flip image \"%ws\" (%08X).\n", filePath.c_str(), hr );
            return false;
        }
        else
        {
            image.swap(timage);
        }
       
    }

    DXGI_FORMAT tformat;
    const DXGI_FORMAT cformat = GetOutputFormat(Flags, isHDR, info.width, info.height);

    if (isHDR)
    {
        tformat = bFloat32HDR ? DXGI_FORMAT_R32G32B32A32_FLOAT : DXGI_FORMAT_R9G9B9E5_SHAREDEXP;
    }
    else
    {
        tformat = bInterpretAsSRGB ? DXGI_FORMAT_R8G8B8A8_UNORM_SRGB : DXGI_FORMAT_R8G8B8A8_UNORM;
    }

    const bool ktx2FastCopy = (ext == L"ktx2" && !bFlipImage && !bBumpMap && IsCompressed(info.format));
    if (!ktx2FastCopy)
    {
        if (bBumpMap)
        {
            std::unique_ptr<ScratchImage> timage(new ScratchImage);

            HRESULT hr = ComputeNormalMap(image->GetImages(), image->GetImageCount(), image->GetMetadata(),
                CNMAP_CHANNEL_LUMINANCE, 10.0f, tformat, *timage);

            if (FAILED(hr))
            {
                Utility::Printf( "Could not compute normal map for \"%ws\" (%08X).\n", filePath.c_str(), hr );
                return false;
            }
            else
            {
                image.swap(timage);
                info.format = tformat;
            }
        }
        else if ( info.format != tformat )
        {
            std::unique_ptr<ScratchImage> timage(new ScratchImage);

            // 16-bit PNG and other formats without an sRGB DXGI variant cannot be
            // retagged above. Explicitly interpret both sides as sRGB so reducing
            // their bit depth preserves encoded RGB samples (alpha stays linear).
            const TEX_FILTER_FLAGS conversionFilter = bInterpretAsSRGB && !isHDR && ext != L"dds" && ext != L"ktx2" ?
                TEX_FILTER_SRGB : TEX_FILTER_DEFAULT;
            HRESULT hr = Convert( image->GetImages(), image->GetImageCount(), image->GetMetadata(),
                tformat, conversionFilter, 0.5f, *timage );

            if (FAILED(hr))
            {
                Utility::Printf( "Could not convert \"%ws\" (%08X).\n", filePath.c_str(), hr );
                return false;
            }
            else
            {
                image.swap(timage);
                info.format = tformat;
            }
        }

        // Handle mipmaps
        if (info.mipLevels == 1)
        {
            std::unique_ptr<ScratchImage> timage(new ScratchImage);

            HRESULT hr = GenerateMipMaps( image->GetImages(), image->GetImageCount(), image->GetMetadata(), TEX_FILTER_DEFAULT, 0, *timage );

            if (FAILED(hr))
            {
                Utility::Printf( "Failing generating mimaps for \"%ws\" (WIC: %08X).\n", filePath.c_str(), hr );
                return false;
            }
            else
            {
                image.swap(timage);
            }
        }

        // Handle compression
        if (bBlockCompress)
        {
            if (info.width % 4 || info.height % 4)
            {
                Utility::Printf( "Texture size (%Iux%Iu) not a multiple of 4 \"%ws\", so skipping compress\n", info.width, info.height, filePath.c_str() );
            }
            else
            {
                std::unique_ptr<ScratchImage> timage(new ScratchImage);

                HRESULT hr = CompressTexture(*image, cformat, *timage);
                if (FAILED(hr))
                {
                    Utility::Printf( "Failing compressing \"%ws\" (WIC: %08X).\n", filePath.c_str(), hr );
                    return false;
                }
                else
                {
                    image.swap(timage);
                }
            }
        }
    }

    // Rename file extension to DDS
    const std::wstring wDest = Utility::RemoveExtension(filePath) + L".dds";
    const std::wstring temporaryFile = wDest + L".tmp." + std::to_wstring(GetCurrentProcessId()) +
        L"." + std::to_wstring(GetCurrentThreadId());
    
    // Save DDS
    HRESULT hr = SaveToDDSFile(image->GetImages(), image->GetImageCount(), image->GetMetadata(), DDS_FLAGS_NONE, temporaryFile.c_str());
    if( FAILED( hr ) )
    {
        Utility::Printf( "Could not write texture to file \"%ws\" (%08X).\n", wDest.c_str(), hr );
        DeleteFileW(temporaryFile.c_str());
        return false;
    }
    // Do not let an old stamp certify new bytes if publication is interrupted,
    // especially for flags (e.g. vertical flip) which do not change the format.
    const std::wstring stampFile = wDest + L".nyxcache";
    if (!DeleteFileW(stampFile.c_str()) && GetLastError() != ERROR_FILE_NOT_FOUND)
    {
        Utility::Printf("Could not invalidate texture cache version: %ws\n", stampFile.c_str());
        DeleteFileW(temporaryFile.c_str());
        return false;
    }
    // Publish only complete output; a failed conversion leaves the previous DDS intact.
    if (!MoveFileExW(temporaryFile.c_str(), wDest.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
    {
        Utility::Printf("Could not replace DDS cache \"%ws\" (%u).\n", wDest.c_str(), GetLastError());
        DeleteFileW(temporaryFile.c_str());
        return false;
    }

    // Publish the stamp only after the complete DDS. Missing/old stamps trigger
    // conversion again; DDS-only packages and authored DDS bypass this check.
    const uint32_t stamp[] = {kTextureCacheMagic, kTextureCacheVersion, Flags};
    const std::wstring temporaryStamp = temporaryFile + L".nyxcache";
    std::ofstream cache(temporaryStamp, std::ios::binary);
    cache.write(reinterpret_cast<const char*>(stamp), sizeof(stamp));
    cache.close();
    if (!cache || !MoveFileExW(temporaryStamp.c_str(), stampFile.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
    {
        Utility::Printf("Could not publish texture cache version: %ws\n", stampFile.c_str());
        DeleteFileW(temporaryStamp.c_str());
        return false;
    }

    return true;
}

namespace
{
    constexpr uint32_t kNyxVtConverterPolicyVersion = 1u;
    // Internal flag stored in NyxVtTextureEntry::ConversionFlags when an active slot
    // was intentionally left empty (unsupported/missing source) so cache validation
    // does not rebuild the entire .nyxvt on every launch unless the source changes.
    constexpr uint32_t kNyxVtSkippedSlotFlag = 1u << 31;

    struct SourceFileStamp
    {
        bool Exists = false;
        uint64_t FileSize = 0;
        int64_t WriteTime = 0;
    };

    SourceFileStamp QuerySourceFileStamp(const std::wstring& path)
    {
        SourceFileStamp stamp;
        struct _stat64 st = {};
        if (_wstat64(path.c_str(), &st) == 0)
        {
            stamp.Exists = true;
            stamp.FileSize = static_cast<uint64_t>(st.st_size);
            stamp.WriteTime = static_cast<int64_t>(st.st_mtime);
        }
        return stamp;
    }

    uint64_t ComputeSceneManifestHash(
        const std::vector<std::wstring>& textureNames,
        const std::vector<uint32_t>& conversionFlags)
    {
        uint64_t hash = Graphics::HashNyxVtBytes(&kNyxVtConverterPolicyVersion, sizeof(kNyxVtConverterPolicyVersion));
        const uint32_t count = static_cast<uint32_t>(textureNames.size());
        hash = Graphics::HashNyxVtBytes(&count, sizeof(count), hash);
        for (size_t i = 0; i < textureNames.size(); ++i)
        {
            const uint64_t pathHash = Graphics::HashNyxVtSourcePath(textureNames[i]);
            hash = Graphics::HashNyxVtBytes(&pathHash, sizeof(pathHash), hash);
            const uint32_t flags = conversionFlags[i];
            hash = Graphics::HashNyxVtBytes(&flags, sizeof(flags), hash);
        }
        return hash;
    }

    struct BuiltVtTexture
    {
        uint32_t Width = 0;
        uint32_t Height = 0;
        DXGI_FORMAT Format = DXGI_FORMAT_UNKNOWN;
        BcEncodeBackend UsedBackend = BcEncodeBackend::Cpu;
        std::vector<ScratchImage> OwnedImages;
        std::vector<Graphics::NyxVtMipSliceInput> MipSlices;
    };

    bool BuildVtMipChainFromSource(
        const std::wstring& filePath,
        uint32_t flags,
        BuiltVtTexture& outTexture,
        Utility::ProgressReporter* progress = nullptr,
        double doneWeightBefore = 0.0,
        double itemWeight = 1.0,
        size_t activeIndex = 0u,
        size_t activeTotal = 0u)
    {
        outTexture = {};

        const bool bInterpretAsSRGB = (flags & kSRGB) != 0;
        const bool bContainsNormals = (flags & kNormalMap) != 0;
        const bool bBumpMap = (flags & kBumpToNormal) != 0;
        const bool bFlipImage = (flags & kFlipVertical) != 0;

        ASSERT(!bInterpretAsSRGB || !bContainsNormals, "Texture cannot be both sRGB and NormalMap: %ws\n", filePath.c_str());

        const std::wstring ext = Utility::ToLower(Utility::GetFileExtension(filePath));
        bool isHdr = false;

        TexMetadata info = {};
        std::unique_ptr<ScratchImage> image(new ScratchImage);
        HRESULT hr = E_FAIL;

        if (ext == L"dds")
        {
            hr = LoadFromDDSFile(filePath.c_str(), DDS_FLAGS_NONE, &info, *image);
            if (SUCCEEDED(hr))
                isHdr = IsHdrDxgiFormat(info.format);
        }
        else if (ext == L"hdr")
        {
            isHdr = true;
            hr = LoadFromHDRFile(filePath.c_str(), &info, *image);
        }
        else if (ext == L"exr")
        {
#ifdef USE_OPENEXR
            isHdr = true;
            hr = LoadFromEXRFile(filePath.c_str(), &info, *image);
#else
            Utility::Printf("OpenEXR not supported for .nyxvt build: \"%ws\".\n", filePath.c_str());
            return false;
#endif
        }
        else if (ext == L"tga")
        {
            hr = LoadFromTGAFile(filePath.c_str(), &info, *image);
        }
        else if (ext == L"ktx2")
        {
            hr = LoadFromKtx2File(filePath.c_str(), GetTextureCompressPolicy().MaxTextureDim, bInterpretAsSRGB, &info, *image);
            if (SUCCEEDED(hr))
                isHdr = IsHdrDxgiFormat(info.format);
        }
        else
        {
            hr = LoadFromWICFile(filePath.c_str(), WIC_FLAGS_IGNORE_SRGB, &info, *image);
        }

        if (FAILED(hr))
        {
            Utility::Printf("Could not load texture \"%ws\" for .nyxvt (%08X).\n", filePath.c_str(), hr);
            return false;
        }

        if (info.dimension != TEX_DIMENSION_TEXTURE2D || info.arraySize != 1)
        {
            Utility::Printf("Unsupported non-2D/array texture \"%ws\" for .nyxvt.\n", filePath.c_str());
            return false;
        }

        if (info.width == 0 || info.height == 0 || info.width > 16384 || info.height > 16384)
        {
            Utility::Printf("Texture size (%Iu,%Iu) out of supported range for \"%ws\".\n",
                info.width, info.height, filePath.c_str());
            return false;
        }

        const DXGI_FORMAT targetBcFormat = isHdr
            ? (info.format == DXGI_FORMAT_BC6H_SF16 ? DXGI_FORMAT_BC6H_SF16 : DXGI_FORMAT_BC6H_UF16)
            : (bInterpretAsSRGB ? DXGI_FORMAT_BC7_UNORM_SRGB : DXGI_FORMAT_BC7_UNORM);
        const size_t fullMipCount = GetFullMipCount(info.width, info.height);

        // Fast lossless repack if the source DDS is already BC6H (HDR) or BC7 (LDR) with a complete mip chain.
        const bool isFastRepackCandidate = (ext == L"dds" || ext == L"ktx2") && !bFlipImage && !bBumpMap && info.mipLevels == fullMipCount &&
            (isHdr
                ? (info.format == DXGI_FORMAT_BC6H_UF16 || info.format == DXGI_FORMAT_BC6H_SF16)
                : (info.format == DXGI_FORMAT_BC7_UNORM || info.format == DXGI_FORMAT_BC7_UNORM_SRGB));
        if (isFastRepackCandidate)
        {
            if (info.format != targetBcFormat)
                image->OverrideFormat(targetBcFormat);

            outTexture.Width = static_cast<uint32_t>(info.width);
            outTexture.Height = static_cast<uint32_t>(info.height);
            outTexture.Format = targetBcFormat;
            outTexture.UsedBackend = BcEncodeBackend::FastRepack;
            outTexture.OwnedImages.push_back(std::move(*image));
            const ScratchImage& stored = outTexture.OwnedImages.back();
            outTexture.MipSlices.resize(fullMipCount);
            for (size_t mip = 0; mip < fullMipCount; ++mip)
            {
                const Image* img = stored.GetImage(mip, 0, 0);
                if (img == nullptr)
                    return false;
                outTexture.MipSlices[mip].Data = img->pixels;
                outTexture.MipSlices[mip].RowPitch = static_cast<uint32_t>(img->rowPitch);
                outTexture.MipSlices[mip].SlicePitch = static_cast<uint32_t>(img->slicePitch);
            }
            return true;
        }

        if (!isHdr && ext != L"dds" && ext != L"ktx2")
        {
            const DXGI_FORMAT interpretedFormat = bInterpretAsSRGB ? MakeSRGB(info.format) : MakeLinear(info.format);
            if (interpretedFormat != info.format && !image->OverrideFormat(interpretedFormat))
            {
                Utility::Printf("Could not interpret texture color space for .nyxvt: %ws\n", filePath.c_str());
                return false;
            }
            info.format = image->GetMetadata().format;
        }

        const DXGI_FORMAT workFormat = isHdr
            ? DXGI_FORMAT_R32G32B32A32_FLOAT
            : (bInterpretAsSRGB ? DXGI_FORMAT_R8G8B8A8_UNORM_SRGB : DXGI_FORMAT_R8G8B8A8_UNORM);
        const size_t workPixelBytes = isHdr ? 16u : 4u;

        if (IsCompressed(info.format))
        {
            std::unique_ptr<ScratchImage> decompressed(new ScratchImage);
            hr = Decompress(image->GetImages(), image->GetImageCount(), image->GetMetadata(), workFormat, *decompressed);
            if (FAILED(hr))
            {
                Utility::Printf("Failed decompressing \"%ws\" for .nyxvt (%08X).\n", filePath.c_str(), hr);
                return false;
            }
            image.swap(decompressed);
            info = image->GetMetadata();
        }

        if (bFlipImage)
        {
            std::unique_ptr<ScratchImage> flipped(new ScratchImage);
            hr = FlipRotate(image->GetImages(), image->GetImageCount(), image->GetMetadata(), TEX_FR_FLIP_VERTICAL, *flipped);
            if (FAILED(hr))
            {
                Utility::Printf("Could not flip image \"%ws\" (%08X).\n", filePath.c_str(), hr);
                return false;
            }
            image.swap(flipped);
            info = image->GetMetadata();
        }

        if (bBumpMap)
        {
            std::unique_ptr<ScratchImage> normalImg(new ScratchImage);
            hr = ComputeNormalMap(image->GetImages(), image->GetImageCount(), image->GetMetadata(),
                CNMAP_CHANNEL_LUMINANCE, 10.0f, workFormat, *normalImg);
            if (FAILED(hr))
            {
                Utility::Printf("Could not compute normal map for \"%ws\" (%08X).\n", filePath.c_str(), hr);
                return false;
            }
            image.swap(normalImg);
            info = image->GetMetadata();
        }
        else if (info.format != workFormat)
        {
            std::unique_ptr<ScratchImage> converted(new ScratchImage);
            const TEX_FILTER_FLAGS conversionFilter = (!isHdr && bInterpretAsSRGB && ext != L"dds" && ext != L"ktx2")
                ? TEX_FILTER_SRGB
                : TEX_FILTER_DEFAULT;
            hr = Convert(image->GetImages(), image->GetImageCount(), image->GetMetadata(),
                workFormat, conversionFilter, 0.5f, *converted);
            if (FAILED(hr))
            {
                Utility::Printf("Could not convert \"%ws\" to working format for .nyxvt (%08X).\n", filePath.c_str(), hr);
                return false;
            }
            image.swap(converted);
            info = image->GetMetadata();
        }

        if (info.mipLevels != fullMipCount)
        {
            const Image* baseImg = image->GetImage(0, 0, 0);
            if (baseImg == nullptr)
                return false;

            std::unique_ptr<ScratchImage> mipChain(new ScratchImage);
            hr = GenerateMipMaps(*baseImg, TEX_FILTER_DEFAULT, 0, *mipChain);
            if (FAILED(hr))
            {
                Utility::Printf("Failed generating mipmaps for \"%ws\" (%08X).\n", filePath.c_str(), hr);
                return false;
            }
            image.swap(mipChain);
            info = image->GetMetadata();
        }

        if (info.mipLevels != fullMipCount)
            return false;

        outTexture.Width = static_cast<uint32_t>(info.width);
        outTexture.Height = static_cast<uint32_t>(info.height);
        outTexture.Format = targetBcFormat;
        outTexture.MipSlices.resize(fullMipCount);

        const std::string baseUtf8 = Utility::WideStringToUTF8(Utility::RemoveBasePath(filePath));
        const char* bcName = isHdr ? "BC6H" : "BC7";
        auto tileCallback = [&](uint32_t tileDone, uint32_t tileTotal)
        {
            if (progress == nullptr || tileTotal == 0u)
                return;
            const double frac = static_cast<double>(tileDone) / static_cast<double>(tileTotal);
            char detail[256];
            std::snprintf(
                detail,
                sizeof(detail),
                "tex %zu/%zu | %s (%ux%u %s tile %u/%u)",
                activeIndex + 1u,
                std::max<size_t>(1u, activeTotal),
                baseUtf8.c_str(),
                outTexture.Width,
                outTexture.Height,
                bcName,
                tileDone,
                tileTotal);
            progress->Update(doneWeightBefore + itemWeight * frac, detail);
        };

        if ((info.width % 4u) == 0u && (info.height % 4u) == 0u)
        {
            ScratchImage compressed;
            hr = CompressTexture(
                *image,
                targetBcFormat,
                compressed,
                baseUtf8.c_str(),
                progress,
                &outTexture.UsedBackend,
                tileCallback);
            if (FAILED(hr))
            {
                Utility::Printf("Failed compressing \"%ws\" to %s (%08X).\n",
                    filePath.c_str(), isHdr ? "BC6H" : "BC7", hr);
                return false;
            }
            outTexture.OwnedImages.push_back(std::move(compressed));
            const ScratchImage& stored = outTexture.OwnedImages.back();
            for (size_t mip = 0; mip < fullMipCount; ++mip)
            {
                const Image* img = stored.GetImage(mip, 0, 0);
                if (img == nullptr)
                    return false;
                outTexture.MipSlices[mip].Data = img->pixels;
                outTexture.MipSlices[mip].RowPitch = static_cast<uint32_t>(img->rowPitch);
                outTexture.MipSlices[mip].SlicePitch = static_cast<uint32_t>(img->slicePitch);
            }
            return true;
        }

        // Unaligned dimensions (e.g., 1025x769): each mip was already downsampled from the exact
        // logical size (1025x769 -> 512x384 -> ...). Pad each unaligned mip by clamping edge pixels
        // to the next 4x4 block boundary so GPU/CPU BC6H/BC7 encoders produce the exact ceil(w/4) x ceil(h/4)
        // block grid without edge darkening.
        outTexture.OwnedImages.resize(fullMipCount);
        for (size_t mip = 0; mip < fullMipCount; ++mip)
        {
            const Image* srcMip = image->GetImage(mip, 0, 0);
            if (srcMip == nullptr)
                return false;

            const size_t mipW = srcMip->width;
            const size_t mipH = srcMip->height;
            const size_t paddedW = (mipW + 3u) & ~size_t(3u);
            const size_t paddedH = (mipH + 3u) & ~size_t(3u);

            ScratchImage singleMip;
            hr = singleMip.Initialize2D(workFormat, paddedW, paddedH, 1, 1);
            if (FAILED(hr))
                return false;

            const Image* dstMip = singleMip.GetImage(0, 0, 0);
            if (dstMip == nullptr)
                return false;

            for (size_t y = 0; y < paddedH; ++y)
            {
                const size_t srcY = std::min(y, mipH - 1u);
                const uint8_t* srcRow = srcMip->pixels + srcY * srcMip->rowPitch;
                uint8_t* dstRow = dstMip->pixels + y * dstMip->rowPitch;
                std::memcpy(dstRow, srcRow, mipW * workPixelBytes);
                if (paddedW > mipW)
                {
                    const uint8_t* edgePixel = srcRow + (mipW - 1u) * workPixelBytes;
                    for (size_t x = mipW; x < paddedW; ++x)
                        std::memcpy(dstRow + x * workPixelBytes, edgePixel, workPixelBytes);
                }
            }

            hr = CompressTexture(
                singleMip,
                targetBcFormat,
                outTexture.OwnedImages[mip],
                baseUtf8.c_str(),
                progress,
                &outTexture.UsedBackend,
                nullptr);
            if (FAILED(hr))
            {
                Utility::Printf("Failed compressing unaligned mip %zu of \"%ws\" to %s (%08X).\n",
                    mip, filePath.c_str(), isHdr ? "BC6H" : "BC7", hr);
                return false;
            }

            const Image* bcImg = outTexture.OwnedImages[mip].GetImage(0, 0, 0);
            if (bcImg == nullptr)
                return false;

            outTexture.MipSlices[mip].Data = bcImg->pixels;
            outTexture.MipSlices[mip].RowPitch = static_cast<uint32_t>(bcImg->rowPitch);
            outTexture.MipSlices[mip].SlicePitch = static_cast<uint32_t>(bcImg->slicePitch);
        }

        return true;
    }

    bool CompileTexturesToNyxVtInternal(
        const std::wstring& nyxvtFile,
        const std::wstring& basePath,
        const std::vector<std::wstring>& textureNames,
        const std::vector<uint32_t>& textureFlags,
        const std::vector<uint8_t>& activeMask,
        bool forceRebuild,
        bool enableLz4)
    {
        if (textureNames.size() != textureFlags.size() || textureNames.size() != activeMask.size())
            return false;

        const size_t textureCount = textureNames.size();
        const uint64_t manifestHash = ComputeSceneManifestHash(textureNames, textureFlags);

        std::vector<SourceFileStamp> sourceStamps(textureCount);
        std::vector<std::wstring> resolvedPaths(textureCount);
        std::vector<uint64_t> pathHashes(textureCount);
        bool anySourceAvailable = false;

        for (size_t i = 0; i < textureCount; ++i)
        {
            if (!activeMask[i])
                continue;

            pathHashes[i] = Graphics::HashNyxVtSourcePath(textureNames[i]);
            const std::wstring originalPath = basePath + textureNames[i];
            sourceStamps[i] = QuerySourceFileStamp(originalPath);
            if (sourceStamps[i].Exists)
            {
                resolvedPaths[i] = originalPath;
                anySourceAvailable = true;
            }
            else
            {
                // Packaged scenes may ship only precompiled .dds files alongside .mini.
                const std::wstring ddsFallback = Utility::RemoveExtension(originalPath) + L".dds";
                const SourceFileStamp ddsStamp = QuerySourceFileStamp(ddsFallback);
                if (ddsStamp.Exists)
                {
                    sourceStamps[i] = ddsStamp;
                    resolvedPaths[i] = ddsFallback;
                    anySourceAvailable = true;
                }
            }
        }

        bool needRebuild = forceRebuild;
        if (!needRebuild)
        {
            Graphics::NyxVtContainer existing;
            std::string openError;
            const Graphics::NyxVtOpenStatus status = existing.Open(nyxvtFile, &openError);
            if (status != Graphics::NyxVtOpenStatus::Ok)
            {
                if (status != Graphics::NyxVtOpenStatus::FileNotFound)
                {
                    Utility::Printf(".nyxvt cache %ws invalid (%s). Rebuilding.\n",
                        Utility::RemoveBasePath(nyxvtFile).c_str(), openError.c_str());
                }
                needRebuild = true;
            }
            else if (existing.GetTextureCount() != textureCount ||
                existing.GetHeader().SourceManifestHash != manifestHash)
            {
                Utility::Printf(".nyxvt cache %ws manifest changed. Rebuilding.\n",
                    Utility::RemoveBasePath(nyxvtFile).c_str());
                needRebuild = true;
            }
            else
            {
                for (size_t i = 0; i < textureCount; ++i)
                {
                    Graphics::NyxVtTextureDesc desc;
                    if (!existing.GetTextureDesc(static_cast<uint32_t>(i), desc))
                    {
                        needRebuild = true;
                        break;
                    }

                    if (!activeMask[i])
                    {
                        if (desc.IsValid())
                        {
                            needRebuild = true;
                            break;
                        }
                        continue;
                    }

                    if (!desc.IsValid())
                    {
                        const bool skippedExplicitly =
                            (desc.ConversionFlags & kNyxVtSkippedSlotFlag) != 0 &&
                            (desc.ConversionFlags & ~kNyxVtSkippedSlotFlag) == textureFlags[i] &&
                            desc.SourcePathHash == pathHashes[i];
                        const bool wasSourcePresent = (desc.SourceFileSize != 0 || desc.SourceWriteTime != 0);
                        const bool sameSourceState =
                            (sourceStamps[i].Exists == wasSourcePresent) &&
                            (!sourceStamps[i].Exists ||
                             (desc.SourceFileSize == sourceStamps[i].FileSize &&
                              desc.SourceWriteTime == sourceStamps[i].WriteTime));
                        if (!skippedExplicitly || !sameSourceState)
                        {
                            needRebuild = true;
                            break;
                        }
                        continue;
                    }

                    const DXGI_FORMAT expectedBc7Format = (textureFlags[i] & kSRGB) != 0
                        ? DXGI_FORMAT_BC7_UNORM_SRGB
                        : DXGI_FORMAT_BC7_UNORM;
                    const std::wstring sourceExt = Utility::ToLower(Utility::GetFileExtension(
                        sourceStamps[i].Exists ? resolvedPaths[i] : textureNames[i]));
                    const bool isBc6hDesc = desc.Format == DXGI_FORMAT_BC6H_UF16 || desc.Format == DXGI_FORMAT_BC6H_SF16;
                    bool formatMatches = false;
                    if (sourceExt == L"hdr" || sourceExt == L"exr")
                        formatMatches = isBc6hDesc;
                    else if (sourceExt == L"dds" || !sourceStamps[i].Exists)
                        formatMatches = (desc.Format == expectedBc7Format) || isBc6hDesc;
                    else
                        formatMatches = (desc.Format == expectedBc7Format);

                    if (!formatMatches ||
                        desc.ConversionFlags != textureFlags[i] ||
                        desc.SourcePathHash != pathHashes[i] ||
                        desc.MipCount != Graphics::ComputeNyxVtFullMipCount(desc.Width, desc.Height))
                    {
                        needRebuild = true;
                        break;
                    }

                    if (sourceStamps[i].Exists &&
                        (desc.SourceFileSize != sourceStamps[i].FileSize ||
                         desc.SourceWriteTime != sourceStamps[i].WriteTime))
                    {
                        Utility::Printf(".nyxvt source changed for texture %ws. Rebuilding %ws.\n",
                            textureNames[i].c_str(), Utility::RemoveBasePath(nyxvtFile).c_str());
                        needRebuild = true;
                        break;
                    }
                }
            }

            if (!needRebuild)
                return true;
        }

        if (textureCount > 0 && !anySourceAvailable)
        {
            // Check if any texture was actually active.
            bool anyActive = false;
            for (uint8_t active : activeMask)
                anyActive |= (active != 0);
            if (anyActive)
            {
                Utility::Printf("Cannot rebuild .nyxvt %ws: no source textures found.\n", nyxvtFile.c_str());
                return false;
            }
        }

        const TextureCompressPolicy policy = GetTextureCompressPolicy();
        size_t activeExistingTotal = 0u;
        double totalWorkWeight = 0.0;
        std::vector<double> itemWeights(textureCount, 0.0);
        for (size_t i = 0; i < textureCount; ++i)
        {
            if (activeMask[i] && sourceStamps[i].Exists)
            {
                ++activeExistingTotal;
                itemWeights[i] = static_cast<double>(std::max<uint64_t>(4096ull, sourceStamps[i].FileSize));
                totalWorkWeight += itemWeights[i];
            }
        }

        Utility::Printf(
            "Building .nyxvt cache \"%ws\" (%zu active/%zu slots, encoder=%s, quality=%s, gpuChunk=%u)...\n",
            Utility::RemoveBasePath(nyxvtFile).c_str(),
            activeExistingTotal,
            textureCount,
            BcEncoderModeName(policy.EncoderMode),
            BcQualityName(policy.Quality),
            policy.GpuTileChunkDim);

        Graphics::NyxVtStreamWriter writer;
        std::string writeError;
        if (!writer.Begin(nyxvtFile, static_cast<uint32_t>(textureCount), manifestHash, kNyxVtConverterPolicyVersion, &writeError))
        {
            Utility::Printf("Failed to begin .nyxvt writer for \"%ws\": %s\n", nyxvtFile.c_str(), writeError.c_str());
            return false;
        }

        const auto buildStart = std::chrono::steady_clock::now();
        Utility::ProgressReporter progress("[cook-vt]", std::max(1.0, totalWorkWeight), 2.0, 0.08);

        size_t activeBuilt = 0;
        size_t activeAttempted = 0;
        size_t gpuEncodedCount = 0;
        size_t cpuEncodedCount = 0;
        size_t repackCount = 0;
        size_t skippedCount = 0;
        uint64_t totalPixels = 0;
        double doneWeight = 0.0;

        for (size_t i = 0; i < textureCount; ++i)
        {
            Graphics::NyxVtTextureInput input;
            input.ConversionFlags = textureFlags[i];
            input.SourcePathHash = pathHashes[i];
            input.SourceFileSize = sourceStamps[i].FileSize;
            input.SourceWriteTime = sourceStamps[i].WriteTime;
            input.EnableLZ4 = enableLz4;

            BuiltVtTexture built;
            bool encoded = false;
            if (activeMask[i] && sourceStamps[i].Exists)
            {
                if (BuildVtMipChainFromSource(
                        resolvedPaths[i],
                        textureFlags[i],
                        built,
                        &progress,
                        doneWeight,
                        itemWeights[i],
                        activeAttempted,
                        activeExistingTotal))
                {
                    input.Width = built.Width;
                    input.Height = built.Height;
                    input.Format = built.Format;
                    input.Mips = built.MipSlices;
                    encoded = true;
                    ++activeBuilt;
                    totalPixels += static_cast<uint64_t>(built.Width) * static_cast<uint64_t>(built.Height);
                    if (built.UsedBackend == BcEncodeBackend::Gpu)
                        ++gpuEncodedCount;
                    else if (built.UsedBackend == BcEncodeBackend::FastRepack)
                        ++repackCount;
                    else
                        ++cpuEncodedCount;
                }
                else
                {
                    ++skippedCount;
                }

                ++activeAttempted;
                doneWeight += itemWeights[i];

                const std::string texBase = Utility::WideStringToUTF8(Utility::RemoveBasePath(resolvedPaths[i]));
                char detail[256];
                if (encoded)
                {
                    std::snprintf(
                        detail,
                        sizeof(detail),
                        "%zu/%zu | %s | %s (%ux%u)",
                        activeAttempted,
                        std::max<size_t>(1u, activeExistingTotal),
                        BcEncodeBackendName(built.UsedBackend),
                        texBase.c_str(),
                        built.Width,
                        built.Height);
                }
                else
                {
                    std::snprintf(
                        detail,
                        sizeof(detail),
                        "%zu/%zu | SKIP %s",
                        activeAttempted,
                        std::max<size_t>(1u, activeExistingTotal),
                        texBase.c_str());
                }
                progress.Update(doneWeight, detail, activeAttempted == activeExistingTotal);
            }

            if (activeMask[i] && !encoded)
                input.ConversionFlags |= kNyxVtSkippedSlotFlag;

            if (!writer.SetTexture(static_cast<uint32_t>(i), input, &writeError))
            {
                progress.LogMessage(std::string("Failed writing texture into .nyxvt: ") + writeError);
                writer.Abort();
                return false;
            }
        }

        if (!writer.Finalize(&writeError))
        {
            progress.LogMessage(std::string("Failed finalizing .nyxvt: ") + writeError);
            return false;
        }

        const double totalSec = std::max(1e-4, std::chrono::duration<double>(std::chrono::steady_clock::now() - buildStart).count());
        const double totalMpx = static_cast<double>(totalPixels) / 1e6;
        char finishSummary[256];
        std::snprintf(
            finishSummary,
            sizeof(finishSummary),
            "tex=%zu (GPU=%zu, CPU=%zu, Repack=%zu, Skip=%zu) | %.1f Mpx (%.2f Mpx/s)",
            activeBuilt,
            gpuEncodedCount,
            cpuEncodedCount,
            repackCount,
            skippedCount,
            totalMpx,
            totalMpx / totalSec);
        progress.Finish(finishSummary);
        return true;
    }
}

void SetTextureCompressPolicy(const TextureCompressPolicy& policy)
{
    std::lock_guard<std::mutex> lock(g_CompressPolicyMutex);
    g_CompressPolicy = policy;
    g_CompressPolicy.GpuTileChunkDim = std::clamp((g_CompressPolicy.GpuTileChunkDim + 3u) & ~3u, 128u, 1024u);
}

TextureCompressPolicy GetTextureCompressPolicy()
{
    std::lock_guard<std::mutex> lock(g_CompressPolicyMutex);
    return g_CompressPolicy;
}

bool CompileTextureToNyxVt(
    const std::wstring& originalFile,
    const std::wstring& nyxvtFile,
    uint32_t flags,
    bool forceRebuild,
    bool enableLz4)
{
    const uint32_t normalizedFlags = flags | kDefaultBC | kQualityBC;
    return CompileTexturesToNyxVtInternal(
        nyxvtFile,
        L"",
        { originalFile },
        { normalizedFlags },
        { 1u },
        forceRebuild,
        enableLz4);
}

bool CompileSceneTexturesToNyxVt(
    const std::wstring& nyxvtFile,
    const std::wstring& basePath,
    const std::vector<std::wstring>& textureNames,
    const std::vector<uint8_t>& textureOptions,
    bool forceRebuild,
    bool enableLz4)
{
    if (textureNames.size() != textureOptions.size())
        return false;

    std::vector<uint32_t> flags(textureOptions.size(), 0u);
    std::vector<uint8_t> active(textureOptions.size(), 0u);
    for (size_t i = 0; i < textureOptions.size(); ++i)
    {
        if (textureOptions[i] != 0xFF)
        {
            active[i] = 1u;
            flags[i] = static_cast<uint32_t>(textureOptions[i]) | kDefaultBC | kQualityBC;
        }
    }

    return CompileTexturesToNyxVtInternal(
        nyxvtFile,
        basePath,
        textureNames,
        flags,
        active,
        forceRebuild,
        enableLz4);
}

bool EncodeVlmTilesBc6hBc7(
    const VlmTileEncodeInput& input,
    VlmEncodedMipChain& outEncoded,
    std::string* outError)
{
    outEncoded = {};
    const size_t expectedElements = static_cast<size_t>(input.Width) * input.Height * 4u;
    const float* layer0Ptr = (input.Layer0Ptr != nullptr)
        ? input.Layer0Ptr
        : (input.Layer0IrradianceRGBA32F.size() == expectedElements ? input.Layer0IrradianceRGBA32F.data() : nullptr);
    const uint8_t* layer1Ptr = (input.Layer1Ptr != nullptr)
        ? input.Layer1Ptr
        : (input.Layer1DirSunVisRGBA8.size() == expectedElements ? input.Layer1DirSunVisRGBA8.data() : nullptr);

    if (input.Width == 0 || input.Height == 0 ||
        (input.Width % 4u) != 0u || (input.Height % 4u) != 0u ||
        layer0Ptr == nullptr || layer1Ptr == nullptr)
    {
        if (outError != nullptr)
            *outError = "EncodeVlmTilesBc6hBc7: invalid dimensions or input buffer sizes";
        return false;
    }

    Utility::ProgressReporter progress("[bake-lighting] Stage 4/4", 4.0, 2.0, 0.08);
    progress.Update(0.0, "Preparing FP32/UNORM8 atlas buffers", true);

    ScratchImage src0;
    if (FAILED(src0.Initialize2D(DXGI_FORMAT_R32G32B32A32_FLOAT, input.Width, input.Height, 1, 1)))
    {
        if (outError != nullptr)
            *outError = "EncodeVlmTilesBc6hBc7: failed to allocate FP32 Layer 0 image";
        return false;
    }
    const Image* img0 = src0.GetImage(0, 0, 0);
    for (uint32_t y = 0; y < input.Height; ++y)
    {
        std::memcpy(
            img0->pixels + static_cast<size_t>(y) * img0->rowPitch,
            layer0Ptr + static_cast<size_t>(y) * input.Width * 4u,
            static_cast<size_t>(input.Width) * 4u * sizeof(float));
    }

    ScratchImage src1;
    if (FAILED(src1.Initialize2D(DXGI_FORMAT_R8G8B8A8_UNORM, input.Width, input.Height, 1, 1)))
    {
        if (outError != nullptr)
            *outError = "EncodeVlmTilesBc6hBc7: failed to allocate UNORM8 Layer 1 image";
        return false;
    }
    const Image* img1 = src1.GetImage(0, 0, 0);
    for (uint32_t y = 0; y < input.Height; ++y)
    {
        std::memcpy(
            img1->pixels + static_cast<size_t>(y) * img1->rowPitch,
            layer1Ptr + static_cast<size_t>(y) * input.Width * 4u,
            static_cast<size_t>(input.Width) * 4u);
    }

    const size_t fullMipCount = GetFullMipCount(input.Width, input.Height);
    ScratchImage mips0;
    ScratchImage mips1;
    const TEX_FILTER_FLAGS mipFilter = static_cast<TEX_FILTER_FLAGS>(TEX_FILTER_BOX | TEX_FILTER_FORCE_NON_WIC);
    const HRESULT hrMips0 = GenerateMipMaps(
        src0.GetImages(), src0.GetImageCount(), src0.GetMetadata(), mipFilter, fullMipCount, mips0);
    const HRESULT hrMips1 = GenerateMipMaps(
        src1.GetImages(), src1.GetImageCount(), src1.GetMetadata(), mipFilter, fullMipCount, mips1);
    if (FAILED(hrMips0) || FAILED(hrMips1))
    {
        if (outError != nullptr)
        {
            char msg[128];
            std::snprintf(msg, sizeof(msg),
                "EncodeVlmTilesBc6hBc7: GenerateMipMaps failed (hr0=0x%08X, hr1=0x%08X)",
                static_cast<unsigned>(hrMips0), static_cast<unsigned>(hrMips1));
            *outError = msg;
        }
        return false;
    }

    progress.Update(1.0, "Encoding Layer 0 BC6H Irradiance", true);

    ScratchImage bc0;
    ScratchImage bc1;
    HRESULT hr0 = E_FAIL;
    HRESULT hr1 = E_FAIL;
    if (input.ParallelCpuFallback)
    {
        const TEX_COMPRESS_FLAGS bc6Flags = BuildCpuCompressFlags(DXGI_FORMAT_BC6H_UF16, input.Quality);
        const TEX_COMPRESS_FLAGS bc7Flags = BuildCpuCompressFlags(DXGI_FORMAT_BC7_UNORM, input.Quality);
        hr0 = Compress(mips0.GetImages(), mips0.GetImageCount(), mips0.GetMetadata(),
            DXGI_FORMAT_BC6H_UF16, bc6Flags, TEX_THRESHOLD_DEFAULT, bc0);
        progress.Update(2.5, "Encoding Layer 1 BC7 Gradient+SunVis", true);
        hr1 = Compress(mips1.GetImages(), mips1.GetImageCount(), mips1.GetMetadata(),
            DXGI_FORMAT_BC7_UNORM, bc7Flags, TEX_THRESHOLD_DEFAULT, bc1);
    }
    else
    {
        auto reportLayer0 = [&progress](uint32_t tileDone, uint32_t tileTotal)
        {
            const double frac = (tileTotal > 0u) ? (static_cast<double>(tileDone) / static_cast<double>(tileTotal)) : 1.0;
            char detail[96];
            std::snprintf(detail, sizeof(detail), "Encoding Layer 0 BC6H (tile %u/%u)", tileDone, tileTotal);
            progress.Update(1.0 + 1.5 * frac, detail, tileDone == tileTotal);
        };
        auto reportLayer1 = [&progress](uint32_t tileDone, uint32_t tileTotal)
        {
            const double frac = (tileTotal > 0u) ? (static_cast<double>(tileDone) / static_cast<double>(tileTotal)) : 1.0;
            char detail[96];
            std::snprintf(detail, sizeof(detail), "Encoding Layer 1 BC7 (tile %u/%u)", tileDone, tileTotal);
            progress.Update(2.5 + 1.5 * frac, detail, tileDone == tileTotal);
        };

        hr0 = CompressTexture(mips0, DXGI_FORMAT_BC6H_UF16, bc0, "VLM_Layer0_BC6H", &progress, nullptr, reportLayer0);
        progress.Update(2.5, "Encoding Layer 1 BC7 Gradient+SunVis", true);
        hr1 = CompressTexture(mips1, DXGI_FORMAT_BC7_UNORM, bc1, "VLM_Layer1_BC7", &progress, nullptr, reportLayer1);
    }

    if (FAILED(hr0) || FAILED(hr1))
    {
        if (outError != nullptr)
        {
            char msg[128];
            std::snprintf(msg, sizeof(msg),
                "EncodeVlmTilesBc6hBc7: BC6H/BC7 compression failed (hr0=0x%08X, hr1=0x%08X)",
                static_cast<unsigned>(hr0), static_cast<unsigned>(hr1));
            *outError = msg;
        }
        return false;
    }

    progress.Update(3.5, "Collecting BC mip slices", true);

    outEncoded.Width = input.Width;
    outEncoded.Height = input.Height;
    outEncoded.Layer0Bc6hMips.resize(fullMipCount);
    outEncoded.Layer1Bc7Mips.resize(fullMipCount);
    outEncoded.RowPitches0.resize(fullMipCount);
    outEncoded.RowPitches1.resize(fullMipCount);

    for (size_t m = 0; m < fullMipCount; ++m)
    {
        const Image* slice0 = bc0.GetImage(m, 0, 0);
        const Image* slice1 = bc1.GetImage(m, 0, 0);
        if (slice0 == nullptr || slice1 == nullptr)
            return false;

        outEncoded.RowPitches0[m] = static_cast<uint32_t>(slice0->rowPitch);
        outEncoded.RowPitches1[m] = static_cast<uint32_t>(slice1->rowPitch);
        outEncoded.Layer0Bc6hMips[m].assign(slice0->pixels, slice0->pixels + slice0->slicePitch);
        outEncoded.Layer1Bc7Mips[m].assign(slice1->pixels, slice1->pixels + slice1->slicePitch);
    }

    char doneDetail[96];
    std::snprintf(doneDetail, sizeof(doneDetail), "%ux%u (%zu mips BC6H+BC7)", input.Width, input.Height, fullMipCount);
    progress.Finish(doneDetail);
    return true;
}
