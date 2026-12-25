#pragma once

#include "pch.h"
#include "GpuBuffer.h"
#include "PathTracedProbeBaker.h"
#include "VectorMath.h"
#include <cstdint>
#include <vector>

class ProgramBinder;

namespace Renderer
{
    class IrradianceProbeGrid
    {
    public:
        IrradianceProbeGrid() = default;
        ~IrradianceProbeGrid() { Shutdown(); }

        bool UploadSh9Grid(
            const void* probeData,
            uint32_t probeCount,
            uint32_t recordStrideBytes,
            const uint32_t gridDim[3],
            const Math::Vector3& origin,
            const Math::Vector3& cellSpacing);

        bool UploadSh9Volumes(
            const void* probeData,
            uint32_t totalProbeCount,
            uint32_t recordStrideBytes,
            const std::vector<ProbeVolumeDesc>& volumes);

        void BindShaderResources(ProgramBinder& binder) const;
        void Shutdown();

        bool IsUploaded() const { return m_Uploaded; }
        uint32_t GetProbeCount() const { return m_ProbeCount; }
        uint32_t GetVolumeCount() const { return static_cast<uint32_t>(m_Volumes.size()); }
        float GetSphereRadius() const;
        const StructuredBuffer& GetSh9ProbeBuffer() const { return m_Sh9ProbeBuffer; }

    private:
        StructuredBuffer m_Sh9ProbeBuffer;
        std::vector<ProbeVolumeDesc> m_Volumes;
        Math::Vector3 m_GridOrigin{ 0.0f, 0.0f, 0.0f };
        Math::Vector3 m_CellSpacing{ 1.0f, 1.0f, 1.0f };
        uint32_t m_GridDim[3] = {};
        uint32_t m_ProbeCount = 0u;
        bool m_Uploaded = false;
    };
}

