#include "DynamicLocalLightArray.h"
#include "ProgramBinder.h"
#include <algorithm>

namespace Renderer
{
    void DynamicLocalLightArray::ResetFrame()
    {
        m_LightCount = 0;
    }

    bool DynamicLocalLightArray::PushFrameLight(const HybridDynamicLight& lightData)
    {
        if (m_LightCount >= kMaxHybridDynamicLights)
            return false;

        HybridDynamicLight sanitized = lightData;
        sanitized.RadiusSq = (std::max)(lightData.RadiusSq, 1e-4f);
        sanitized.InvRadiusSq = 1.0f / sanitized.RadiusSq;
        m_Lights[m_LightCount++] = sanitized;
        return true;
    }

    void DynamicLocalLightArray::BindConstantBuffer(ProgramBinder& binder) const
    {
        ProgramVar cb = binder["g_HybridDynamicLights"];
        if (!cb.IsValid())
            return;

        cb["DynamicLightCount"].Set(m_LightCount);
        // Individual struct array slots are bound only when shader reflects g_HybridDynamicLights.
        for (uint32_t i = 0; i < kMaxHybridDynamicLights; ++i)
        {
            const HybridDynamicLight& src = (i < m_LightCount) ? m_Lights[i] : HybridDynamicLight{};
            ProgramVar elem = cb["Lights"][i];
            if (elem.IsValid())
            {
                elem["Position"].Set(src.Position);
                elem["RadiusSq"].Set(src.RadiusSq);
                elem["Color"].Set(src.Color);
                elem["InvRadiusSq"].Set(src.InvRadiusSq);
            }
        }
    }
}
