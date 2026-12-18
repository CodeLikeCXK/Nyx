#pragma once

#include "pch.h"
#include "IrradianceProbeGrid.h"
#include <cstdint>
#include <memory>
#include <string>

class ProgramBinder;

namespace Renderer
{
    class ProbeVolumeSystem
    {
    public:
        ProbeVolumeSystem() = default;
        ~ProbeVolumeSystem() { Shutdown(); }

        bool LoadProbeArchive(const std::wstring& probePath, std::string* outError = nullptr);
        void BindToLightingPass(ProgramBinder& binder) const;
        void EvaluateDynamicObjectLighting() const;
        void Shutdown();

        bool IsLoaded() const { return m_Loaded; }
        const IrradianceProbeGrid* GetIrradianceGrid() const { return m_IrradianceGrid.get(); }

    private:
        std::unique_ptr<IrradianceProbeGrid> m_IrradianceGrid;
        bool m_Loaded = false;
    };
}

