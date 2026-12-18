#include "ProbeVolumeSystem.h"
#include "PathTracedProbeBaker.h"
#include "ProgramBinder.h"
#include <filesystem>
#include <fstream>
#include <vector>

namespace Renderer
{
    bool ProbeVolumeSystem::LoadProbeArchive(const std::wstring& probePath, std::string* outError)
    {
        Shutdown();

        std::ifstream ifs(std::filesystem::path(probePath), std::ios::binary);
        if (!ifs.is_open())
        {
            if (outError != nullptr)
                *outError = "Failed to open probe archive";
            return false;
        }

        ProbeArchiveHeader hdr = {};
        ifs.read(reinterpret_cast<char*>(&hdr), sizeof(hdr));
        if (!ifs.good() || hdr.Magic != kProbeArchiveMagic || hdr.Version != kProbeArchiveVersion || hdr.ProbeCount == 0u)
        {
            if (outError != nullptr)
                *outError = "Invalid probe archive header";
            return false;
        }

        std::vector<Sh9ProbeRecord> probes(hdr.ProbeCount);
        ifs.read(reinterpret_cast<char*>(probes.data()), probes.size() * sizeof(Sh9ProbeRecord));
        if (!ifs.good())
        {
            if (outError != nullptr)
                *outError = "Truncated probe archive payload";
            return false;
        }

        auto grid = std::make_unique<IrradianceProbeGrid>();
        const Math::Vector3 origin(hdr.GridOrigin[0], hdr.GridOrigin[1], hdr.GridOrigin[2]);
        const Math::Vector3 spacing(hdr.CellSpacing[0], hdr.CellSpacing[1], hdr.CellSpacing[2]);
        if (!grid->UploadSh9Grid(probes.data(), hdr.ProbeCount, sizeof(Sh9ProbeRecord), hdr.GridDim, origin, spacing))
        {
            if (outError != nullptr)
                *outError = "Failed to upload SH9 probe grid";
            return false;
        }

        m_IrradianceGrid = std::move(grid);
        m_Loaded = true;
        return true;
    }

    void ProbeVolumeSystem::BindToLightingPass(ProgramBinder& binder) const
    {
        if (m_Loaded && m_IrradianceGrid)
            m_IrradianceGrid->BindShaderResources(binder);
    }

    void ProbeVolumeSystem::EvaluateDynamicObjectLighting() const
    {
    }

    void ProbeVolumeSystem::Shutdown()
    {
        if (m_IrradianceGrid)
        {
            m_IrradianceGrid->Shutdown();
            m_IrradianceGrid.reset();
        }
        m_Loaded = false;
    }
}

