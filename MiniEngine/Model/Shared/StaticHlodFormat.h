#pragma once

#include <cstdint>

namespace Renderer
{
    inline constexpr uint32_t kStaticHlodMagic = 0x444C484Eu; // 'NHLD'
    inline constexpr uint32_t kStaticHlodVersion = 3u;

    inline constexpr uint32_t kStaticHlodVertFlagHasUv0    = 1u << 0u;
    inline constexpr uint32_t kStaticHlodVertFlagAlphaTest = 1u << 1u;
    inline constexpr uint32_t kStaticHlodVertFlagTwoSided  = 1u << 2u;
    inline constexpr uint16_t kStaticHlodInvalidMaterial   = 0xFFFFu;

    struct StaticHlodHeader
    {
        uint32_t Magic = kStaticHlodMagic;
        uint32_t Version = kStaticHlodVersion;
        uint32_t ClusterCount = 0u;
        uint32_t VertexCount = 0u;
        uint32_t IndexCount = 0u;
        uint32_t TotalChildDrawCount = 0u;
        uint32_t LegacyProxyDrawCount = 0u;
        uint32_t Flags = 0u;
        float SwitchDistanceDefault = 55.0f;
        float HysteresisDefault = 0.85f;
    };
    static_assert(sizeof(StaticHlodHeader) == 40, "StaticHlodHeader size mismatch");

    struct StaticHlodClusterDesc
    {
        uint32_t Id = 0u;
        float BBoxMin[3] = {};
        float BBoxMax[3] = {};
        float SwitchDistance = 55.0f;
        float Hysteresis = 0.85f;
        uint32_t VertexOffset = 0u;
        uint32_t VertexCount = 0u;
        uint32_t IndexOffset = 0u;
        uint32_t IndexCount = 0u;
        uint32_t ChildDrawOffset = 0u;
        uint32_t ChildDrawCount = 0u;
    };
    static_assert(sizeof(StaticHlodClusterDesc) == 60, "StaticHlodClusterDesc size mismatch");

    struct StaticHlodVertex
    {
        float Pos[3] = {};                      // World-space position (single-instance scene space)
        uint32_t PackedOctNormal = 0u;          // Low16=oct.x UNORM16, High16=oct.y UNORM16
        uint32_t BaseColorSrgb8Ao8 = 0xFFFFFFFFu; // R8G8B8 sRGB8 + A8 baked AO
        uint32_t RoughMetalFlags = 0u;          // [15:0]=MaterialIndex (0xFFFF=invalid), [23:16]=BakedSunVis8, [31:24]=VertFlags
        float AtlasUv[2] = {};                  // Decoded source UV0 (Route II bindless material sampling)
    };
    static_assert(sizeof(StaticHlodVertex) == 32, "StaticHlodVertex must be 32 bytes to match StaticHlodGBuffer.slang");
}
