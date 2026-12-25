#include "IrradianceProbeGrid.h"
#include "GraphicsCore.h"
#include "ProgramBinder.h"
#include <algorithm>

namespace Renderer
{
    bool IrradianceProbeGrid::UploadSh9Grid(
        const void* probeData,
        uint32_t probeCount,
        uint32_t recordStrideBytes,
        const uint32_t gridDim[3],
        const Math::Vector3& origin,
        const Math::Vector3& cellSpacing)
    {
        ProbeVolumeDesc vol = {};
        vol.GridOrigin[0] = static_cast<float>(origin.GetX());
        vol.GridOrigin[1] = static_cast<float>(origin.GetY());
        vol.GridOrigin[2] = static_cast<float>(origin.GetZ());
        vol.ProbeOffset = 0u;
        vol.CellSpacing[0] = static_cast<float>(cellSpacing.GetX());
        vol.CellSpacing[1] = static_cast<float>(cellSpacing.GetY());
        vol.CellSpacing[2] = static_cast<float>(cellSpacing.GetZ());
        vol.ProbeCount = probeCount;
        std::copy_n(gridDim, 3, vol.GridDim);
        vol.Priority = 0.0f;
        return UploadSh9Volumes(probeData, probeCount, recordStrideBytes, { vol });
    }

    bool IrradianceProbeGrid::UploadSh9Volumes(
        const void* probeData,
        uint32_t totalProbeCount,
        uint32_t recordStrideBytes,
        const std::vector<ProbeVolumeDesc>& volumes)
    {
        Shutdown();
        if (probeData == nullptr || totalProbeCount == 0u || recordStrideBytes == 0u || volumes.empty())
            return false;

        m_ProbeCount = totalProbeCount;
        m_Volumes = volumes;
        if (m_Volumes.size() > kMaxProbeVolumes)
            m_Volumes.resize(kMaxProbeVolumes);

        const ProbeVolumeDesc& primary = m_Volumes[0];
        std::copy_n(primary.GridDim, 3, m_GridDim);
        m_GridOrigin = Math::Vector3(primary.GridOrigin[0], primary.GridOrigin[1], primary.GridOrigin[2]);
        m_CellSpacing = Math::Vector3(primary.CellSpacing[0], primary.CellSpacing[1], primary.CellSpacing[2]);

        if (Graphics::g_Device != nullptr)
        {
            m_Sh9ProbeBuffer.Create(
                L"BakedGI: Sh9ProbeBuffer",
                totalProbeCount,
                recordStrideBytes,
                probeData);
        }

        m_Uploaded = true;
        return true;
    }

    float IrradianceProbeGrid::GetSphereRadius() const
    {
        float minSpacing = std::min({
            static_cast<float>(m_CellSpacing.GetX()),
            static_cast<float>(m_CellSpacing.GetY()),
            static_cast<float>(m_CellSpacing.GetZ()) });
        for (const ProbeVolumeDesc& v : m_Volumes)
        {
            minSpacing = std::min({ minSpacing, v.CellSpacing[0], v.CellSpacing[1], v.CellSpacing[2] });
        }
        return std::clamp(minSpacing * 0.14f, 0.12f, 0.45f);
    }

    void IrradianceProbeGrid::BindShaderResources(ProgramBinder& binder) const
    {
        if (!m_Uploaded)
            return;

        if (m_Sh9ProbeBuffer.GetResource() != nullptr)
            binder.SetRootBufferSRV("g_Sh9ProbeGrid", m_Sh9ProbeBuffer);

        ProgramVar cb = binder["g_ProbeGridConstants"];
        if (cb.IsValid())
        {
            const uint32_t volCount = static_cast<uint32_t>(std::min<size_t>(m_Volumes.size(), kMaxProbeVolumes));
            cb["VolumeCount"].Set(volCount);
            cb["TotalProbeCount"].Set(m_ProbeCount);
            cb["SphereRadius"].Set(GetSphereRadius());
            for (uint32_t i = 0u; i < kMaxProbeVolumes; ++i)
            {
                ProgramVar elem = cb["Volumes"][i];
                if (!elem.IsValid())
                    continue;
                if (i < volCount)
                {
                    const ProbeVolumeDesc& v = m_Volumes[i];
                    elem["GridOrigin"].Set(DirectX::XMFLOAT3(v.GridOrigin[0], v.GridOrigin[1], v.GridOrigin[2]));
                    elem["ProbeOffset"].Set(v.ProbeOffset);
                    elem["CellSpacing"].Set(DirectX::XMFLOAT3(v.CellSpacing[0], v.CellSpacing[1], v.CellSpacing[2]));
                    elem["ProbeCount"].Set(v.ProbeCount);
                    elem["GridDim"].Set(DirectX::XMUINT3(v.GridDim[0], v.GridDim[1], v.GridDim[2]));
                    elem["Priority"].Set(v.Priority);
                }
                else
                {
                    elem["GridOrigin"].Set(DirectX::XMFLOAT3(0.0f, 0.0f, 0.0f));
                    elem["ProbeOffset"].Set(0u);
                    elem["CellSpacing"].Set(DirectX::XMFLOAT3(1.0f, 1.0f, 1.0f));
                    elem["ProbeCount"].Set(0u);
                    elem["GridDim"].Set(DirectX::XMUINT3(0u, 0u, 0u));
                    elem["Priority"].Set(0.0f);
                }
            }
        }
    }

    void IrradianceProbeGrid::Shutdown()
    {
        m_Sh9ProbeBuffer.Destroy();
        m_Volumes.clear();
        m_ProbeCount = 0u;
        std::fill_n(m_GridDim, 3, 0u);
        m_Uploaded = false;
    }
}

