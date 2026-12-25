#pragma once

#include <array>
#include <cstdint>
#include <string>
#include <vector>

inline constexpr uint32_t kVlmChartLutBucketCount = 3u * 2u * 8u * 8u * 8u; // 3072
inline constexpr uint32_t kVlmChartLutMagic = 0x54554C56u; // 'VLUT'
inline constexpr uint32_t kVlmChartLutVersion = 2u;

struct VlmInstanceTransform
{
    float ScaleU = 0.0f;
    float ScaleV = 0.0f;
    float OffsetU = 0.0f;
    float OffsetV = 0.0f;
};
static_assert(sizeof(VlmInstanceTransform) == 16u, "Keep VlmInstanceTransform 16-byte aligned for GPU StructuredBuffer");

struct VlmChartLutEntry
{
    float LocalMin[2] = {};
    float LocalMax[2] = {};
    float AtlasOffset[2] = {};
    float AtlasScale[2] = {};
};
static_assert(sizeof(VlmChartLutEntry) == 32u, "Keep VlmChartLutEntry 32-byte aligned for GPU StructuredBuffer");

struct MeshPrimitiveLmInput
{
    std::vector<float> PositionsXYZ;
    std::vector<uint32_t> Indices;
};

struct MeshPrimitiveLmOutput
{
    std::vector<float> CornerLmUv01;
    float TotalLocalSurfaceArea = 0.0f;
    uint32_t ChartCount = 0u;
};

struct LightmapChart
{
    uint32_t ChartId = 0;
    std::vector<uint32_t> TriangleIndices;
    float CentroidWS[3] = {};
    uint64_t MortonCode = 0;
    float LocalMin[2] = {};
    float LocalMax[2] = {};
    uint32_t AtlasX = 0;
    uint32_t AtlasY = 0;
    uint32_t AtlasW = 0;
    uint32_t AtlasH = 0;
    uint32_t BucketFlatIndex = 0;
    uint8_t AxisProjection = 0; // 0=YZ (+-X), 1=XZ (+-Y), 2=XY (+-Z)
};

struct LightmapUvMeshInput
{
    std::vector<float> PositionsXYZ;
    std::vector<float> NormalsXYZ;
    std::vector<uint32_t> Indices;
    uint32_t AtlasResolution = 1024u;
};

struct LightmapUvResult
{
    uint32_t AtlasResolution = 1024u;
    uint32_t ChartCount = 0u;
    uint32_t TileBorderPx = 4u;
    float SceneMin[3] = {};
    float SceneMax[3] = {};
    std::vector<float> LmUv01;
    std::vector<uint8_t> LmUvSeamVertexFlags;
    std::vector<LightmapChart> Charts;
    std::vector<VlmChartLutEntry> ChartLut;
    float CoverageRatio = 0.0f;
};

class LightmapUvGenerator
{
public:
    LightmapUvGenerator() = default;
    explicit LightmapUvGenerator(uint32_t tileBorderPx, float texelsPerMeter, uint32_t atlasResolution = 1024u)
        : m_TileBorderPx(tileBorderPx)
        , m_TexelsPerMeter(texelsPerMeter)
        , m_AtlasResolution(atlasResolution)
    {
    }

    bool GenerateNonOverlappingLmUv(const LightmapUvMeshInput& meshData, LightmapUvResult& outResult) const;
    bool GenerateMeshPrimitivesLmUv(
        const std::vector<MeshPrimitiveLmInput>& primitives,
        std::vector<MeshPrimitiveLmOutput>& outOutputs,
        uint32_t virtualChartGrid = 512u) const;
    static bool PackInstanceRectsToAtlas(
        const std::vector<float>& nodeWorldAreas,
        uint32_t atlasRes,
        uint32_t gutterPx,
        std::vector<VlmInstanceTransform>& outTransforms,
        float minAreaSqMeters = 0.0f);
    void PackMortonAlignedCharts(
        std::vector<LightmapChart>& charts,
        uint32_t atlasSize,
        bool blockAlign4x4 = true) const;
    bool WriteLmMetaAndManifest(const std::wstring& metaPath, const LightmapUvResult& result) const;

    uint32_t GetTileBorderPx() const { return m_TileBorderPx; }
    float GetTexelsPerMeter() const { return m_TexelsPerMeter; }
    uint32_t GetAtlasResolution() const { return m_AtlasResolution; }

private:
    uint32_t m_TileBorderPx = 4u;
    float m_TexelsPerMeter = 4.0f;
    uint32_t m_AtlasResolution = 1024u;
};

