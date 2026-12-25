#include "ProbeVolumeSystem.h"
#include "PathTracedProbeBaker.h"
#include "ProgramBinder.h"
#include <algorithm>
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
        if (!ifs.good() || hdr.Magic != kProbeArchiveMagic || hdr.ProbeCount == 0u ||
            (hdr.Version != kProbeArchiveVersion && hdr.Version != kProbeArchiveLegacyVersion))
        {
            if (outError != nullptr)
                *outError = "Invalid probe archive header";
            return false;
        }

        std::vector<ProbeVolumeDesc> volumes;
        std::vector<Sh9ProbeRecord> probes(hdr.ProbeCount);

        if (hdr.Version == kProbeArchiveLegacyVersion)
        {
            std::vector<Sh9ProbeRecordLegacy> legacy(hdr.ProbeCount);
            ifs.read(reinterpret_cast<char*>(legacy.data()), legacy.size() * sizeof(Sh9ProbeRecordLegacy));
            if (!ifs.good())
            {
                if (outError != nullptr)
                    *outError = "Truncated legacy probe archive payload";
                return false;
            }
            for (size_t i = 0; i < legacy.size(); ++i)
            {
                std::copy_n(legacy[i].Position, 3, probes[i].Position);
                probes[i].Validity = legacy[i].Validity;
                std::copy_n(legacy[i].ShR, 9, probes[i].ShR);
                std::copy_n(legacy[i].ShG, 9, probes[i].ShG);
                std::copy_n(legacy[i].ShB, 9, probes[i].ShB);
                probes[i].SunVisibility = 1.0f;
            }

            ProbeVolumeDesc vol0 = {};
            std::copy_n(hdr.GridOrigin, 3, vol0.GridOrigin);
            vol0.ProbeOffset = 0u;
            std::copy_n(hdr.CellSpacing, 3, vol0.CellSpacing);
            vol0.ProbeCount = hdr.ProbeCount;
            std::copy_n(hdr.GridDim, 3, vol0.GridDim);
            vol0.Priority = 0.0f;
            volumes.push_back(vol0);
        }
        else
        {
            uint32_t volCount = 0u;
            ifs.read(reinterpret_cast<char*>(&volCount), sizeof(volCount));
            if (!ifs.good() || volCount == 0u || volCount > kMaxProbeVolumes)
            {
                if (outError != nullptr)
                    *outError = "Invalid probe volume count";
                return false;
            }
            volumes.resize(volCount);
            ifs.read(reinterpret_cast<char*>(volumes.data()), volumes.size() * sizeof(ProbeVolumeDesc));
            ifs.read(reinterpret_cast<char*>(probes.data()), probes.size() * sizeof(Sh9ProbeRecord));
            if (!ifs.good())
            {
                if (outError != nullptr)
                    *outError = "Truncated v2 probe archive payload";
                return false;
            }
        }

        auto grid = std::make_unique<IrradianceProbeGrid>();
        if (!grid->UploadSh9Volumes(probes.data(), hdr.ProbeCount, sizeof(Sh9ProbeRecord), volumes))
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

