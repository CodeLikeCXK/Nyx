#include "pch.h"
#include "SpatialUpscalerBackend.h"
#include "ColorBuffer.h"
#include "CommandContext.h"
#include "GraphicsCommon.h"
#include "CompiledShaders/ReconstructionFallbackCS.h"

namespace Reconstruction
{
    using namespace Graphics;

    void SpatialUpscalerBackend::Initialize()
    {
        if (m_Initialized)
            return;

        m_RootSig.Reset(2, 1);
        m_RootSig[0].InitAsDescriptorRange(D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 0, 1);
        m_RootSig[1].InitAsDescriptorRange(D3D12_DESCRIPTOR_RANGE_TYPE_UAV, 0, 1);
        m_RootSig.InitStaticSampler(0, SamplerLinearClampDesc);
        m_RootSig.Finalize(L"SpatialUpscalerBackend");

        m_EasuPSO.SetRootSignature(m_RootSig);
        m_EasuPSO.SetComputeShader(g_pReconstructionFallbackCS, sizeof(g_pReconstructionFallbackCS));
        m_EasuPSO.Finalize();

        m_RcasPSO.SetRootSignature(m_RootSig);
        m_RcasPSO.SetComputeShader(g_pReconstructionFallbackCS, sizeof(g_pReconstructionFallbackCS));
        m_RcasPSO.Finalize();

        m_Initialized = true;
    }

    void SpatialUpscalerBackend::Shutdown()
    {
        m_Initialized = false;
    }

    void SpatialUpscalerBackend::UpscaleAndSharpen(ComputeContext& ctx, ColorBuffer& srcColor, ColorBuffer& dstColor)
    {
        if (!m_Initialized)
            Initialize();

        ctx.SetRootSignature(m_RootSig);
        ctx.SetPipelineState(m_EasuPSO);
        ctx.TransitionResource(srcColor, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
        ctx.TransitionResource(dstColor, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        ctx.SetDynamicDescriptor(0, 0, srcColor.GetSRV());
        ctx.SetDynamicDescriptor(1, 0, dstColor.GetUAV());
        ctx.Dispatch2D(dstColor.GetWidth(), dstColor.GetHeight());
    }
}
