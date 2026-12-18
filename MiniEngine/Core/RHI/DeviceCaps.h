#pragma once
// @uml-node: DeviceCaps
// @uml-phase: P0
// @uml-status: new

#include <cstdint>
#include <d3d12.h>
#include <dxgi1_4.h>
#include <string>

namespace Graphics
{
    enum class FeatureTier : uint8_t
    {
        Full = 0,
        Compatibility,
        Baker
    };

    struct DeviceCaps
    {
        FeatureTier Tier = FeatureTier::Compatibility;
        D3D_SHADER_MODEL HighestShaderModel = D3D_SHADER_MODEL_6_0;
        D3D12_RESOURCE_BINDING_TIER ResourceBindingTier = D3D12_RESOURCE_BINDING_TIER_1;
        D3D12_TILED_RESOURCES_TIER TiledResourcesTier = D3D12_TILED_RESOURCES_TIER_NOT_SUPPORTED;
        D3D12_SAMPLER_FEEDBACK_TIER SamplerFeedbackTier = D3D12_SAMPLER_FEEDBACK_TIER_NOT_SUPPORTED;
        D3D12_RAYTRACING_TIER RaytracingTier = D3D12_RAYTRACING_TIER_NOT_SUPPORTED;
        bool MeshShaderSupported = false;
        bool Int64AtomicSupported = false;
        bool Int64ShaderOpsSupported = false;
        bool IsUMA = false;
        bool IsTileBasedRenderer = false;
        bool UnalignedBlockTexturesSupported = false;
        uint64_t DedicatedVideoMemoryBytes = 0;
        uint64_t SharedSystemMemoryBytes = 0;
        uint64_t LocalBudgetBytes = 0;
        std::wstring AdapterDescription;
    };

    FeatureTier SelectFeatureTier(const DeviceCaps& caps, bool bakerMode = false);
    DeviceCaps ProbeDeviceCaps(ID3D12Device* device, IDXGIAdapter1* adapter, bool bakerMode = false);
    const char* FeatureTierToString(FeatureTier tier);
} // namespace Graphics
