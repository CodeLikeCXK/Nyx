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
        Shutdown();
        if (probeData == nullptr || probeCount == 0u || recordStrideBytes == 0u)
            return false;

        m_ProbeCount = probeCount;
        std::copy_n(gridDim, 3, m_GridDim);
        m_GridOrigin = origin;
        m_CellSpacing = cellSpacing;

        if (Graphics::g_Device != nullptr)
        {
            m_Sh9ProbeBuffer.Create(
                L"BakedGI: Sh9ProbeBuffer",
                probeCount,
                recordStrideBytes,
                probeData);
        }

        m_Uploaded = true;
        return true;
    }

    float IrradianceProbeGrid::GetSphereRadius() const
    {
        const float minSpacing = std::min({
            static_cast<float>(m_CellSpacing.GetX()),
            static_cast<float>(m_CellSpacing.GetY()),
            static_cast<float>(m_CellSpacing.GetZ()) });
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
            cb["GridOrigin"].Set(DirectX::XMFLOAT3(
                static_cast<float>(m_GridOrigin.GetX()),
                static_cast<float>(m_GridOrigin.GetY()),
                static_cast<float>(m_GridOrigin.GetZ())));
            cb["CellSpacing"].Set(DirectX::XMFLOAT3(
                static_cast<float>(m_CellSpacing.GetX()),
                static_cast<float>(m_CellSpacing.GetY()),
                static_cast<float>(m_CellSpacing.GetZ())));
            cb["GridDim"].Set(DirectX::XMUINT3(m_GridDim[0], m_GridDim[1], m_GridDim[2]));
            cb["ProbeCount"].Set(m_ProbeCount);
            cb["SphereRadius"].Set(GetSphereRadius());
        }
    }

    void IrradianceProbeGrid::Shutdown()
    {
        m_Sh9ProbeBuffer.Destroy();
        m_ProbeCount = 0u;
        std::fill_n(m_GridDim, 3, 0u);
        m_Uploaded = false;
    }
}

