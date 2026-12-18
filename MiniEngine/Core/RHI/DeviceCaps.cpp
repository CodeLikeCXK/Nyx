#include "pch.h"
// @uml-node: DeviceCaps
// @uml-phase: P0

#include "DeviceCaps.h"

namespace Graphics
{
    FeatureTier SelectFeatureTier(const DeviceCaps& caps, bool bakerMode)
    {
        if (bakerMode)
            return FeatureTier::Baker;

        const bool supportsFullSm66 =
            caps.HighestShaderModel >= D3D_SHADER_MODEL_6_6 &&
            caps.MeshShaderSupported &&
            caps.Int64AtomicSupported;

        return supportsFullSm66 ? FeatureTier::Full : FeatureTier::Compatibility;
    }

    DeviceCaps ProbeDeviceCaps(ID3D12Device* device, IDXGIAdapter1* adapter, bool bakerMode)
    {
        DeviceCaps caps = {};
        if (device == nullptr)
        {
            caps.Tier = SelectFeatureTier(caps, bakerMode);
            return caps;
        }

        // Probe highest supported Shader Model (6.6 down to 6.0).
        const D3D_SHADER_MODEL candidateModels[] = {
            D3D_SHADER_MODEL_6_6,
            D3D_SHADER_MODEL_6_5,
            D3D_SHADER_MODEL_6_4,
            D3D_SHADER_MODEL_6_3,
            D3D_SHADER_MODEL_6_2,
            D3D_SHADER_MODEL_6_1,
            D3D_SHADER_MODEL_6_0,
        };
        for (D3D_SHADER_MODEL candidate : candidateModels)
        {
            D3D12_FEATURE_DATA_SHADER_MODEL smData = { candidate };
            if (SUCCEEDED(device->CheckFeatureSupport(D3D12_FEATURE_SHADER_MODEL, &smData, sizeof(smData))) &&
                smData.HighestShaderModel >= candidate)
            {
                caps.HighestShaderModel = smData.HighestShaderModel;
                break;
            }
        }

        D3D12_FEATURE_DATA_D3D12_OPTIONS options = {};
        if (SUCCEEDED(device->CheckFeatureSupport(D3D12_FEATURE_D3D12_OPTIONS, &options, sizeof(options))))
        {
            caps.ResourceBindingTier = options.ResourceBindingTier;
            caps.TiledResourcesTier = options.TiledResourcesTier;
        }

        D3D12_FEATURE_DATA_D3D12_OPTIONS1 options1 = {};
        if (SUCCEEDED(device->CheckFeatureSupport(D3D12_FEATURE_D3D12_OPTIONS1, &options1, sizeof(options1))))
        {
            caps.Int64ShaderOpsSupported = (options1.Int64ShaderOps != FALSE);
        }

        D3D12_FEATURE_DATA_D3D12_OPTIONS5 options5 = {};
        if (SUCCEEDED(device->CheckFeatureSupport(D3D12_FEATURE_D3D12_OPTIONS5, &options5, sizeof(options5))))
        {
            caps.RaytracingTier = options5.RaytracingTier;
        }

        D3D12_FEATURE_DATA_D3D12_OPTIONS7 options7 = {};
        if (SUCCEEDED(device->CheckFeatureSupport(D3D12_FEATURE_D3D12_OPTIONS7, &options7, sizeof(options7))))
        {
            caps.MeshShaderSupported = (options7.MeshShaderTier != D3D12_MESH_SHADER_TIER_NOT_SUPPORTED);
            caps.SamplerFeedbackTier = options7.SamplerFeedbackTier;
        }

        D3D12_FEATURE_DATA_D3D12_OPTIONS8 options8 = {};
        if (SUCCEEDED(device->CheckFeatureSupport(D3D12_FEATURE_D3D12_OPTIONS8, &options8, sizeof(options8))))
        {
            caps.UnalignedBlockTexturesSupported = (options8.UnalignedBlockTexturesSupported != FALSE);
        }

        D3D12_FEATURE_DATA_D3D12_OPTIONS9 options9 = {};
        if (SUCCEEDED(device->CheckFeatureSupport(D3D12_FEATURE_D3D12_OPTIONS9, &options9, sizeof(options9))))
        {
            caps.Int64AtomicSupported = (options9.AtomicInt64OnTypedResourceSupported != FALSE);
        }

        D3D12_FEATURE_DATA_ARCHITECTURE arch = {};
        if (SUCCEEDED(device->CheckFeatureSupport(D3D12_FEATURE_ARCHITECTURE, &arch, sizeof(arch))))
        {
            caps.IsUMA = (arch.UMA != FALSE);
            caps.IsTileBasedRenderer = (arch.TileBasedRenderer != FALSE);
        }

        if (adapter != nullptr)
        {
            DXGI_ADAPTER_DESC1 desc = {};
            if (SUCCEEDED(adapter->GetDesc1(&desc)))
            {
                caps.DedicatedVideoMemoryBytes = desc.DedicatedVideoMemory;
                caps.SharedSystemMemoryBytes = desc.SharedSystemMemory;
                caps.AdapterDescription = desc.Description;
            }

            Microsoft::WRL::ComPtr<IDXGIAdapter3> adapter3;
            if (SUCCEEDED(adapter->QueryInterface(IID_PPV_ARGS(&adapter3))))
            {
                DXGI_QUERY_VIDEO_MEMORY_INFO vmi = {};
                if (SUCCEEDED(adapter3->QueryVideoMemoryInfo(0, DXGI_MEMORY_SEGMENT_GROUP_LOCAL, &vmi)))
                {
                    caps.LocalBudgetBytes = vmi.Budget;
                }
            }
        }

        caps.Tier = SelectFeatureTier(caps, bakerMode);
        return caps;
    }

    const char* FeatureTierToString(FeatureTier tier)
    {
        switch (tier)
        {
        case FeatureTier::Full: return "Full";
        case FeatureTier::Compatibility: return "Compatibility";
        case FeatureTier::Baker: return "Baker";
        default: return "Unknown";
        }
    }
} // namespace Graphics
