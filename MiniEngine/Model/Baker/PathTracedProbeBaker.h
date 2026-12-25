#pragma once

#include "IGpuRayTracer.h"
#include "ProxyBvhBuilder.h"
#include <cstdint>
#include <string>
#include <vector>

class ComputeContext;

namespace Renderer
{
    inline constexpr uint32_t kProbeArchiveMagic = 0x5058594Eu; // 'NYXP'
    inline constexpr uint32_t kProbeArchiveVersion = 2u;
    inline constexpr uint32_t kProbeArchiveLegacyVersion = 1u;
    inline constexpr uint32_t kMaxProbeVolumes = 8u;

    struct ProbeArchiveHeader
    {
        uint32_t Magic = kProbeArchiveMagic;
        uint32_t Version = kProbeArchiveVersion;
        uint32_t GridDim[3] = { 8u, 4u, 8u };
        uint32_t ProbeCount = 0u;
        float GridOrigin[3] = {};
        float CellSpacing[3] = { 1.0f, 1.0f, 1.0f };
    };

    struct ProbeVolumeDesc
    {
        float GridOrigin[3] = {};
        uint32_t ProbeOffset = 0u;
        float CellSpacing[3] = { 1.0f, 1.0f, 1.0f };
        uint32_t ProbeCount = 0u;
        uint32_t GridDim[3] = { 1u, 1u, 1u };
        float Priority = 0.0f;
    };
    static_assert(sizeof(ProbeVolumeDesc) == 48u, "ProbeVolumeDesc must match Slang ProbeVolumeGpu");

    struct ProbeVolumeSpec
    {
        float BoundsMin[3] = {};
        float BoundsMax[3] = {};
        uint32_t GridDim[3] = { 8u, 4u, 8u };
        float Priority = 1.0f;
    };

    struct Sh9ProbeRecordLegacy
    {
        float Position[3] = {};
        float Validity = 1.0f;
        float ShR[9] = {};
        float ShG[9] = {};
        float ShB[9] = {};
    };
    static_assert(sizeof(Sh9ProbeRecordLegacy) == 124u);

    struct Sh9ProbeRecord
    {
        float Position[3] = {};
        float Validity = 1.0f;
        float ShR[9] = {};
        float ShG[9] = {};
        float ShB[9] = {};
        float SunVisibility = 1.0f;
    };
    static_assert(sizeof(Sh9ProbeRecord) == 128u, "Sh9ProbeRecord must be 32 floats for shader stride");

    struct ProbeBakeConfig
    {
        uint32_t GridDim[3] = { 8u, 4u, 8u };
        uint32_t SamplesPerProbe = 32u;
        float SunDirection[3] = { 0.408248f, -0.816497f, 0.408248f };
        float SunColor[3] = { 1.0f, 0.96f, 0.90f };
        float SunIntensity = 10.0f;
        float SkyIntensity = 1.0f;
        bool TightPercentilePrimaryBounds = true;
        std::vector<ProbeVolumeSpec> ExtraVolumes;
    };

    class PathTracedProbeBaker
    {
    public:
        explicit PathTracedProbeBaker(IGpuRayTracer* rayTracer = nullptr)
            : m_RayTracer(rayTracer)
        {
        }

        void SetRayTracer(IGpuRayTracer* rayTracer) { m_RayTracer = rayTracer; }

        void RelocateTrappedProbes(
            const ProxySceneGeometry& scene,
            const Bvh4Blas& blas,
            const ProbeBakeConfig& cfg);

        bool BakeIrradianceSh9Grid(
            ComputeContext* ctx,
            const ProxySceneGeometry& scene,
            const Bvh4Blas& blas,
            const ProbeBakeConfig& cfg);

        void BakeChebyshevAndReflectionProbes_P3();

        bool ExportProbeArchive(const std::wstring& outPath, std::string* outError = nullptr) const;

        const ProbeArchiveHeader& GetHeader() const { return m_Header; }
        const std::vector<ProbeVolumeDesc>& GetVolumes() const { return m_Volumes; }
        const std::vector<Sh9ProbeRecord>& GetProbes() const { return m_Probes; }
        uint32_t GetRelocatedProbeCount() const { return m_RelocatedCount; }

    private:
        IGpuRayTracer* m_RayTracer = nullptr;
        ProbeArchiveHeader m_Header = {};
        std::vector<ProbeVolumeDesc> m_Volumes;
        std::vector<Sh9ProbeRecord> m_Probes;
        uint32_t m_RelocatedCount = 0u;
    };
}

