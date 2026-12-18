#pragma once

#include <array>
#include <cstdint>
#include "VectorMath.h"

class ProgramBinder;

namespace Renderer
{
    struct HybridDynamicLight
    {
        DirectX::XMFLOAT3 Position = { 0.0f, 0.0f, 0.0f };
        float RadiusSq = 1.0f;
        DirectX::XMFLOAT3 Color = { 1.0f, 1.0f, 1.0f };
        float InvRadiusSq = 1.0f;
    };

    struct alignas(16) HybridDynamicLightsCbData
    {
        uint32_t DynamicLightCount = 0;
        uint32_t Padding[3] = {};
        std::array<HybridDynamicLight, 16> Lights = {};
    };

    class DynamicLocalLightArray
    {
    public:
        static constexpr uint32_t kMaxHybridDynamicLights = 16u;

        void ResetFrame();
        bool PushFrameLight(const HybridDynamicLight& lightData);
        uint32_t GetLightCount() const { return m_LightCount; }
        const std::array<HybridDynamicLight, kMaxHybridDynamicLights>& GetLights() const { return m_Lights; }
        void BindConstantBuffer(ProgramBinder& binder) const;

    private:
        std::array<HybridDynamicLight, kMaxHybridDynamicLights> m_Lights = {};
        uint32_t m_LightCount = 0;
    };
}
