//
// Copyright (c) Microsoft. All rights reserved.
// This code is licensed under the MIT License (MIT).
// THIS CODE IS PROVIDED *AS IS* WITHOUT WARRANTY OF
// ANY KIND, EITHER EXPRESS OR IMPLIED, INCLUDING ANY
// IMPLIED WARRANTIES OF FITNESS FOR A PARTICULAR
// PURPOSE, MERCHANTABILITY, OR NON-INFRINGEMENT.
//
// Developed by Minigraph
//
// Author:  James Stanard 
//

#include "pch.h"
#include "GraphicsCore.h"
#include "GpuMemory.h"
#include "GameCore.h"
#include "BufferManager.h"
#include "GpuTimeManager.h"
#include "IBL.h"
#include "TextureManager.h"
#include "PostEffects.h"
#include "SSAO.h"
#include "XeGTAO.h"
#include "TextRenderer.h"
#include "ColorBuffer.h"
#include "SystemTime.h"
#include "SamplerManager.h"
#include "DescriptorHeap.h"
#include "CommandContext.h"
#include "CommandListManager.h"
#include "RootSignature.h"
#include "CommandSignature.h"
#include "ParticleEffectManager.h"
#include "GraphRenderer.h"
#include "TemporalEffects.h"
#include "Display.h"
#include <dxgi1_4.h>

#pragma comment(lib, "d3d12.lib") 

#ifdef _GAMING_DESKTOP
    #include <winreg.h>		// To read the registry
#endif

using namespace Math;

namespace Graphics
{
#ifndef RELEASE
    const GUID WKPDID_D3DDebugObjectName = { 0x429b8c22,0x9188,0x4b0c, { 0x87,0x42,0xac,0xb0,0xbf,0x85,0xc2,0x00 }};
#endif

    bool g_bTypedUAVLoadSupport_R11G11B10_FLOAT = false;
    bool g_bTypedUAVLoadSupport_R16G16B16A16_FLOAT = false;
    bool g_bUnalignedBlockTexturesSupported = false;
    D3D12_TILED_RESOURCES_TIER g_TiledResourcesTier = D3D12_TILED_RESOURCES_TIER_NOT_SUPPORTED;
    D3D12_SAMPLER_FEEDBACK_TIER g_SamplerFeedbackTier = D3D12_SAMPLER_FEEDBACK_TIER_NOT_SUPPORTED;
    bool g_bVirtualTexturingSupported = false;

    ID3D12Device2* g_Device = nullptr;
    DeviceCaps g_DeviceCaps = {};
    static uint64_t s_DedicatedVideoMemory = 0;

    const DeviceCaps& GetDeviceCaps()
    {
        return g_DeviceCaps;
    }

    bool QueryVideoMemoryInfo(VideoMemoryInfo& info)
    {
        info = {};
        GpuMemory::BudgetStats budget{};
        if (!GpuMemory::IsInitialized() || !GpuMemory::GetBudgetStats(budget))
            return false;
        info = {s_DedicatedVideoMemory, budget.LocalBudgetBytes, budget.LocalUsageBytes};
        return true;
    }

    VideoMemoryPressure EvaluateVideoMemoryPressure(const VideoMemoryInfo& info)
    {
        if (info.Budget == 0u)
            return VideoMemoryPressure::Ample;
        if (info.CurrentUsage > info.Budget)
            return VideoMemoryPressure::OverBudget;
        const uint64_t tenthBudget = info.Budget / 10u;
        const uint64_t headroom = (tenthBudget > (256ull << 20)) ? tenthBudget : (256ull << 20);
        if (headroom > info.Budget)
            return VideoMemoryPressure::Tight;
        return (info.CurrentUsage <= info.Budget - headroom)
            ? VideoMemoryPressure::Ample
            : VideoMemoryPressure::Tight;
    }

    VideoMemoryPressure QueryVideoMemoryPressure(VideoMemoryInfo* outInfo)
    {
        VideoMemoryInfo info{};
        const bool ok = QueryVideoMemoryInfo(info);
        if (outInfo != nullptr)
            *outInfo = info;
        return ok ? EvaluateVideoMemoryPressure(info) : VideoMemoryPressure::Ample;
    }

    static float ComputeVideoMemoryLoad(const VideoMemoryInfo& info)
    {
        return (info.Budget > 0u)
            ? static_cast<float>(static_cast<double>(info.CurrentUsage) / static_cast<double>(info.Budget))
            : 0.0f;
    }

    void VideoMemoryPressureBias::Reset(const VideoMemoryInfo& info)
    {
        SmoothedLoad = ComputeVideoMemoryLoad(info);
        Bias = 0.0f;
    }

    float VideoMemoryPressureBias::Update(const VideoMemoryInfo& info, VideoMemoryPressure pressure,
        bool enabled, bool frozen, float maxBias,
        float tightStep, float overBudgetStep, float relaxStep)
    {
        const float load = ComputeVideoMemoryLoad(info);
        if (!enabled)
        {
            SmoothedLoad = load;
            Bias = 0.0f;
            return Bias;
        }
        if (frozen)
            return Bias;

        SmoothedLoad += (load - SmoothedLoad) * 0.05f;
        if (pressure == VideoMemoryPressure::OverBudget)
            Bias += overBudgetStep;
        else if (pressure == VideoMemoryPressure::Tight || SmoothedLoad > 0.85f)
            Bias += tightStep;
        else if (pressure == VideoMemoryPressure::Ample && SmoothedLoad < 0.70f)
            Bias -= relaxStep;

        if (Bias < 0.0f)
            Bias = 0.0f;
        else if (Bias > maxBias)
            Bias = maxBias;
        return Bias;
    }

    CommandListManager g_CommandManager;
    ContextManager g_ContextManager;

    D3D_FEATURE_LEVEL g_D3DFeatureLevel = D3D_FEATURE_LEVEL_11_0;

    DescriptorAllocator g_DescriptorAllocator[D3D12_DESCRIPTOR_HEAP_TYPE_NUM_TYPES] =
    {
        D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV,
        D3D12_DESCRIPTOR_HEAP_TYPE_SAMPLER,
        D3D12_DESCRIPTOR_HEAP_TYPE_RTV,
        D3D12_DESCRIPTOR_HEAP_TYPE_DSV
    };

    static const uint32_t vendorID_Nvidia   = 0x10DE;
    static const uint32_t vendorID_AMD      = 0x1002;
    static const uint32_t vendorID_Intel    = 0x8086;

    uint32_t GetDesiredGPUVendor()
    {
        uint32_t desiredVendor = 0;

        std::wstring vendorVal;
        if (CommandLineArgs::GetString(L"vendor", vendorVal))
        {
            // Convert to lower case
            std::transform(vendorVal.begin(), vendorVal.end(), vendorVal.begin(), std::towlower);

            if (vendorVal.find(L"amd") != std::wstring::npos)
            {
                desiredVendor = vendorID_AMD;
            }
            else if (vendorVal.find(L"nvidia") != std::wstring::npos || vendorVal.find(L"nvd") != std::wstring::npos ||
                vendorVal.find(L"nvda") != std::wstring::npos || vendorVal.find(L"nv") != std::wstring::npos)
            {
                desiredVendor = vendorID_Nvidia;
            }
            else if (vendorVal.find(L"intel") != std::wstring::npos || vendorVal.find(L"intc") != std::wstring::npos)
            {
                desiredVendor = vendorID_Intel;
            }
        }

        return desiredVendor;
    }

    const wchar_t* GPUVendorToString(uint32_t vendorID)
    {
        switch (vendorID)
        {
        case vendorID_Nvidia:
            return L"Nvidia";
        case vendorID_AMD:
            return L"AMD";
        case vendorID_Intel:
            return L"Intel";
        default:
            return L"Unknown";
            break;
        }
    }

    uint32_t GetVendorIdFromDevice(ID3D12Device* pDevice)
    {
        LUID luid = pDevice->GetAdapterLuid();

        // Obtain the DXGI factory
        Microsoft::WRL::ComPtr<IDXGIFactory4> dxgiFactory;
        ASSERT_SUCCEEDED(CreateDXGIFactory2(0, MY_IID_PPV_ARGS(&dxgiFactory)));

        Microsoft::WRL::ComPtr<IDXGIAdapter1> pAdapter;

        if (SUCCEEDED(dxgiFactory->EnumAdapterByLuid(luid, MY_IID_PPV_ARGS(&pAdapter))))
        {
            DXGI_ADAPTER_DESC1 desc;
            if(SUCCEEDED(pAdapter->GetDesc1(&desc)))
            {
                return desc.VendorId;
            }
        }

        return 0;
    }

    bool IsDeviceNvidia(ID3D12Device* pDevice)
    {
        return GetVendorIdFromDevice(pDevice) == vendorID_Nvidia;
    }

    bool IsDeviceAMD(ID3D12Device* pDevice)
    {
        return GetVendorIdFromDevice(pDevice) == vendorID_AMD;
    }

    bool IsDeviceIntel(ID3D12Device* pDevice)
    {
        return GetVendorIdFromDevice(pDevice) == vendorID_Intel;
    }

    bool IsShaderModelSupported(ID3D12Device* pDevice, D3D_SHADER_MODEL ShaderModel)
    {
		D3D12_FEATURE_DATA_SHADER_MODEL shaderModel = { ShaderModel };
        return !FAILED(pDevice->CheckFeatureSupport(D3D12_FEATURE_SHADER_MODEL, &shaderModel, sizeof(shaderModel)));
    }

    bool IsRootSignatureVersionSupported(ID3D12Device* pDevice, D3D_ROOT_SIGNATURE_VERSION Version)
    {
		D3D12_FEATURE_DATA_ROOT_SIGNATURE RootSignatureVersion = { Version };
        return !FAILED(pDevice->CheckFeatureSupport(D3D12_FEATURE_ROOT_SIGNATURE, &RootSignatureVersion, sizeof(RootSignatureVersion)));
    }

    bool QueryUnalignedBlockTexturesSupported(ID3D12Device* pDevice)
    {
        if (pDevice == nullptr)
            return false;

        D3D12_FEATURE_DATA_D3D12_OPTIONS8 options8 = {};
        if (FAILED(pDevice->CheckFeatureSupport(D3D12_FEATURE_D3D12_OPTIONS8, &options8, sizeof(options8))))
            return false;

        return options8.UnalignedBlockTexturesSupported != FALSE;
    }

	// Check adapter support for DirectX Raytracing.
	bool IsDirectXRaytracingSupported(ID3D12Device* testDevice)
	{
		D3D12_FEATURE_DATA_D3D12_OPTIONS5 featureSupport = {};

        if (FAILED(testDevice->CheckFeatureSupport(D3D12_FEATURE_D3D12_OPTIONS5, &featureSupport, sizeof(featureSupport))))
            return false;

        return featureSupport.RaytracingTier != D3D12_RAYTRACING_TIER_NOT_SUPPORTED;
	}
}

// Shared core device initialization (supports both windowed runtime and headless CLI baker).
static bool InitializeDeviceCore(bool RequireDXRSupport, bool forceWarp, bool bakerMode)
{
    Microsoft::WRL::ComPtr<ID3D12Device2> pDevice;

    uint32_t useDebugLayers = 0;
    CommandLineArgs::GetInteger(L"debug", useDebugLayers);
#if _DEBUG
    // Default to true for debug builds
    useDebugLayers = 1;
#endif

    DWORD dxgiFactoryFlags = 0;

    if (useDebugLayers)
    {
        Microsoft::WRL::ComPtr<ID3D12Debug> debugInterface;
        if (SUCCEEDED(D3D12GetDebugInterface(MY_IID_PPV_ARGS(&debugInterface))))
        {
            debugInterface->EnableDebugLayer();

            uint32_t useGPUBasedValidation = 0;
            CommandLineArgs::GetInteger(L"gpu_debug", useGPUBasedValidation);
            if (useGPUBasedValidation)
            {
                Microsoft::WRL::ComPtr<ID3D12Debug1> debugInterface1;
                if (SUCCEEDED((debugInterface->QueryInterface(MY_IID_PPV_ARGS(&debugInterface1)))))
                {
                    debugInterface1->SetEnableGPUBasedValidation(true);
                }
            }
        }
        else
        {
            Utility::Print("WARNING:  Unable to enable D3D12 debug validation layer\n");
        }

#if _DEBUG
        Microsoft::WRL::ComPtr<IDXGIInfoQueue> dxgiInfoQueue;
        if (SUCCEEDED(DXGIGetDebugInterface1(0, IID_PPV_ARGS(dxgiInfoQueue.GetAddressOf()))))
        {
            dxgiFactoryFlags = DXGI_CREATE_FACTORY_DEBUG;

            dxgiInfoQueue->SetBreakOnSeverity(DXGI_DEBUG_ALL, DXGI_INFO_QUEUE_MESSAGE_SEVERITY_ERROR, true);
            dxgiInfoQueue->SetBreakOnSeverity(DXGI_DEBUG_ALL, DXGI_INFO_QUEUE_MESSAGE_SEVERITY_CORRUPTION, true);

            DXGI_INFO_QUEUE_MESSAGE_ID hide[] =
            {
                80 /* IDXGISwapChain::GetContainingOutput: The swapchain's adapter does not control the output on which the swapchain's window resides. */,
            };
            DXGI_INFO_QUEUE_FILTER filter = {};
            filter.DenyList.NumIDs = _countof(hide);
            filter.DenyList.pIDList = hide;
            dxgiInfoQueue->AddStorageFilterEntries(DXGI_DEBUG_DXGI, &filter);
        }
#endif
    }

    // Obtain the DXGI factory
    Microsoft::WRL::ComPtr<IDXGIFactory6> dxgiFactory;
    ASSERT_SUCCEEDED(CreateDXGIFactory2(dxgiFactoryFlags, MY_IID_PPV_ARGS(&dxgiFactory)));

    // Create the D3D graphics device
    Microsoft::WRL::ComPtr<IDXGIAdapter1> pAdapter;

    uint32_t bUseWarpDriver = forceWarp ? 1u : 0u;
    if (!forceWarp)
        CommandLineArgs::GetInteger(L"warp", bUseWarpDriver);

    uint32_t desiredVendor = Graphics::GetDesiredGPUVendor();

    if (desiredVendor)
    {
        Utility::Printf(L"Looking for a %s GPU\n", Graphics::GPUVendorToString(desiredVendor));
    }

    // Temporary workaround because SetStablePowerState() is crashing
    D3D12EnableExperimentalFeatures(0, nullptr, nullptr, nullptr);

    if (!bUseWarpDriver)
    {
        for (UINT i = 0;
            SUCCEEDED(dxgiFactory->EnumAdapterByGpuPreference(
                i,
                DXGI_GPU_PREFERENCE_HIGH_PERFORMANCE,
                IID_PPV_ARGS(pAdapter.ReleaseAndGetAddressOf())));
            ++i)
        {
            if (!pAdapter)
                break;

            DXGI_ADAPTER_DESC1 desc = {};
            if (FAILED(pAdapter->GetDesc1(&desc)))
                continue;

            if ((desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) ||
                (desiredVendor && desc.VendorId != desiredVendor))
                continue;

            if (FAILED(D3D12CreateDevice(
                pAdapter.Get(),
                D3D_FEATURE_LEVEL_11_0,
                IID_PPV_ARGS(&Graphics::g_Device))))
                continue;

            Utility::Printf(L"Selected GPU:  %s (%u MB)\n", desc.Description, desc.DedicatedVideoMemory >> 20);
            break;
        }
    }

    if (RequireDXRSupport && !Graphics::g_Device)
    {
        Utility::Printf("Unable to find a DXR-capable device. Halting.\n");
        if (!bakerMode)
            __debugbreak();
        return false;
    }

    if (Graphics::g_Device == nullptr)
    {
        if (bUseWarpDriver)
            Utility::Print("WARP software adapter requested.  Initializing...\n");
        else
            Utility::Print("Failed to find a hardware adapter.  Falling back to WARP.\n");
        if (FAILED(dxgiFactory->EnumWarpAdapter(MY_IID_PPV_ARGS(&pAdapter))))
            return false;
        if (FAILED(D3D12CreateDevice(pAdapter.Get(), D3D_FEATURE_LEVEL_11_0, MY_IID_PPV_ARGS(&pDevice))))
            return false;
        Graphics::g_Device = pDevice.Detach();
    }
#ifndef RELEASE
    else
    {
        bool DeveloperModeEnabled = false;

        // Look in the Windows Registry to determine if Developer Mode is enabled
        HKEY hKey;
        LSTATUS result = RegOpenKeyEx(HKEY_LOCAL_MACHINE, L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\AppModelUnlock", 0, KEY_READ, &hKey);
        if (result == ERROR_SUCCESS)
        {
            DWORD keyValue, keySize = sizeof(DWORD);
            result = RegQueryValueEx(hKey, L"AllowDevelopmentWithoutDevLicense", 0, NULL, (byte*)&keyValue, &keySize);
            if (result == ERROR_SUCCESS && keyValue == 1)
                DeveloperModeEnabled = true;
            RegCloseKey(hKey);
        }

        WARN_ONCE_IF_NOT(DeveloperModeEnabled, "Enable Developer Mode on Windows 10 to get consistent profiling results");

        // Prevent the GPU from overclocking or underclocking to get consistent timings
        if (DeveloperModeEnabled)
            Graphics::g_Device->SetStablePowerState(TRUE);
    }
#endif

    // Retain dedicated VRAM capacity of the selected adapter (including WARP fallback).
    if (pAdapter != nullptr)
    {
        DXGI_ADAPTER_DESC1 adapterDesc{};
        pAdapter->GetDesc1(&adapterDesc);
        Graphics::s_DedicatedVideoMemory = adapterDesc.DedicatedVideoMemory;
    }

#if _DEBUG
    ID3D12InfoQueue* pInfoQueue = nullptr;
    if (SUCCEEDED(Graphics::g_Device->QueryInterface(MY_IID_PPV_ARGS(&pInfoQueue))))
    {
        D3D12_MESSAGE_SEVERITY Severities[] =
        {
            D3D12_MESSAGE_SEVERITY_INFO
        };

        D3D12_MESSAGE_ID DenyIds[] =
        {
            D3D12_MESSAGE_ID_INVALID_DESCRIPTOR_HANDLE,
            D3D12_MESSAGE_ID_CREATEGRAPHICSPIPELINESTATE_PS_OUTPUT_RT_OUTPUT_MISMATCH,
            D3D12_MESSAGE_ID_COMMAND_LIST_DESCRIPTOR_TABLE_NOT_SET,
            D3D12_MESSAGE_ID_RESOURCE_BARRIER_DUPLICATE_SUBRESOURCE_TRANSITIONS,
            D3D12_MESSAGE_ID_CREATERESOURCE_STATE_IGNORED,
        };

        D3D12_INFO_QUEUE_FILTER NewFilter = {};
        NewFilter.DenyList.NumSeverities = _countof(Severities);
        NewFilter.DenyList.pSeverityList = Severities;
        NewFilter.DenyList.NumIDs = _countof(DenyIds);
        NewFilter.DenyList.pIDList = DenyIds;

        pInfoQueue->PushStorageFilter(&NewFilter);
        pInfoQueue->Release();
    }
#endif

    Graphics::g_TiledResourcesTier = D3D12_TILED_RESOURCES_TIER_NOT_SUPPORTED;
    Graphics::g_SamplerFeedbackTier = D3D12_SAMPLER_FEEDBACK_TIER_NOT_SUPPORTED;
    Graphics::g_bVirtualTexturingSupported = false;

    D3D12_FEATURE_DATA_D3D12_OPTIONS FeatureData = {};
    if (SUCCEEDED(Graphics::g_Device->CheckFeatureSupport(D3D12_FEATURE_D3D12_OPTIONS, &FeatureData, sizeof(FeatureData))))
    {
        Graphics::g_TiledResourcesTier = FeatureData.TiledResourcesTier;

        if (FeatureData.TypedUAVLoadAdditionalFormats)
        {
            D3D12_FEATURE_DATA_FORMAT_SUPPORT Support =
            {
                DXGI_FORMAT_R11G11B10_FLOAT, D3D12_FORMAT_SUPPORT1_NONE, D3D12_FORMAT_SUPPORT2_NONE
            };

            if (SUCCEEDED(Graphics::g_Device->CheckFeatureSupport(D3D12_FEATURE_FORMAT_SUPPORT, &Support, sizeof(Support))) &&
                (Support.Support2 & D3D12_FORMAT_SUPPORT2_UAV_TYPED_LOAD) != 0)
            {
                Graphics::g_bTypedUAVLoadSupport_R11G11B10_FLOAT = true;
            }

            Support.Format = DXGI_FORMAT_R16G16B16A16_FLOAT;

            if (SUCCEEDED(Graphics::g_Device->CheckFeatureSupport(D3D12_FEATURE_FORMAT_SUPPORT, &Support, sizeof(Support))) &&
                (Support.Support2 & D3D12_FORMAT_SUPPORT2_UAV_TYPED_LOAD) != 0)
            {
                Graphics::g_bTypedUAVLoadSupport_R16G16B16A16_FLOAT = true;
            }
        }
    }

    D3D12_FEATURE_DATA_D3D12_OPTIONS7 Options7 = {};
    if (SUCCEEDED(Graphics::g_Device->CheckFeatureSupport(D3D12_FEATURE_D3D12_OPTIONS7, &Options7, sizeof(Options7))))
    {
        Graphics::g_SamplerFeedbackTier = Options7.SamplerFeedbackTier;
    }

    Graphics::g_bVirtualTexturingSupported =
        (Graphics::g_TiledResourcesTier >= D3D12_TILED_RESOURCES_TIER_2) &&
        (Graphics::g_SamplerFeedbackTier >= D3D12_SAMPLER_FEEDBACK_TIER_0_9);
    Utility::Printf("D3D12 VirtualTexturingSupported: %s (TiledResourcesTier=%u, SamplerFeedbackTier=%u)\n",
        Graphics::g_bVirtualTexturingSupported ? "true" : "false",
        static_cast<uint32_t>(Graphics::g_TiledResourcesTier),
        static_cast<uint32_t>(Graphics::g_SamplerFeedbackTier));

    Graphics::g_bUnalignedBlockTexturesSupported = Graphics::QueryUnalignedBlockTexturesSupported(Graphics::g_Device);
    Utility::Printf("D3D12 UnalignedBlockTexturesSupported: %s\n", Graphics::g_bUnalignedBlockTexturesSupported ? "true" : "false");

    Graphics::g_DeviceCaps = Graphics::ProbeDeviceCaps(Graphics::g_Device, pAdapter.Get(), bakerMode);
    Utility::Printf("DeviceCaps: Tier=%s, HighestSM=0x%X, BindingTier=%u, TiledTier=%u, FeedbackTier=%u, MeshShader=%s, Int64Atomic=%s, UMA=%s, TBDR=%s\n",
        Graphics::FeatureTierToString(Graphics::g_DeviceCaps.Tier),
        static_cast<uint32_t>(Graphics::g_DeviceCaps.HighestShaderModel),
        static_cast<uint32_t>(Graphics::g_DeviceCaps.ResourceBindingTier),
        static_cast<uint32_t>(Graphics::g_DeviceCaps.TiledResourcesTier),
        static_cast<uint32_t>(Graphics::g_DeviceCaps.SamplerFeedbackTier),
        Graphics::g_DeviceCaps.MeshShaderSupported ? "true" : "false",
        Graphics::g_DeviceCaps.Int64AtomicSupported ? "true" : "false",
        Graphics::g_DeviceCaps.IsUMA ? "true" : "false",
        Graphics::g_DeviceCaps.IsTileBasedRenderer ? "true" : "false");

    GpuMemory::Initialize(Graphics::g_Device, pAdapter.Get());
    Graphics::g_CommandManager.Create(Graphics::g_Device);
    Graphics::InitializeCommonState();
    return true;
}

// Initialize the DirectX resources required to run (windowed runtime).
void Graphics::Initialize(bool RequireDXRSupport)
{
    if (!InitializeDeviceCore(RequireDXRSupport, false, false))
        return;

    Display::Initialize();

    GpuTimeManager::Initialize(4096);
    TemporalEffects::Initialize();
    PostEffects::Initialize();
    SSAO::Initialize();
    XeGTAO::Initialize();
    // Legacy text/graph UI disabled in favor of ImGui.
    ParticleEffectManager::Initialize(3840, 2160);
}

// Initialize headless compute/D3D12 context for CLI baking without window or swap-chain dependencies.
bool Graphics::InitializeHeadless(bool useWarp)
{
    return InitializeDeviceCore(false, useWarp, true);
}

void Graphics::ShutdownHeadless(void)
{
    if (g_Device == nullptr)
        return;

    g_CommandManager.IdleGPU();

    CommandContext::DestroyAllContexts();
    g_CommandManager.Shutdown();
    PSO::DestroyAll();
    RootSignature::DestroyAll();
    DescriptorAllocator::DestroyAll();

    DestroyCommonState();
    GpuMemory::Shutdown();

    s_DedicatedVideoMemory = 0;
    g_DeviceCaps = {};
    g_bUnalignedBlockTexturesSupported = false;
    g_TiledResourcesTier = D3D12_TILED_RESOURCES_TIER_NOT_SUPPORTED;
    g_SamplerFeedbackTier = D3D12_SAMPLER_FEEDBACK_TIER_NOT_SUPPORTED;
    g_bVirtualTexturingSupported = false;
    g_Device->Release();
    g_Device = nullptr;
}

void Graphics::Shutdown( void )
{
    g_CommandManager.IdleGPU();

    CommandContext::DestroyAllContexts();
    g_CommandManager.Shutdown();
    GpuTimeManager::Shutdown();
    PSO::DestroyAll();
    RootSignature::DestroyAll();
    DescriptorAllocator::DestroyAll();

    IBL::Shutdown();
    TextureManager::Shutdown();
    DestroyCommonState();
    DestroyRenderingBuffers();
    TemporalEffects::Shutdown();
    PostEffects::Shutdown();
    SSAO::Shutdown();
    XeGTAO::Shutdown();
    // Legacy text/graph UI disabled in favor of ImGui.
    ParticleEffectManager::Shutdown();
    Display::Shutdown();
    GpuMemory::Shutdown();

#if defined(_GAMING_DESKTOP) && defined(_DEBUG)
    ID3D12DebugDevice* debugInterface;
    if (SUCCEEDED(g_Device->QueryInterface(&debugInterface)))
    {
        debugInterface->ReportLiveDeviceObjects(D3D12_RLDO_DETAIL | D3D12_RLDO_IGNORE_INTERNAL);
        debugInterface->Release();
    }
#endif

    s_DedicatedVideoMemory = 0;
    g_DeviceCaps = {};
    g_bUnalignedBlockTexturesSupported = false;
    g_TiledResourcesTier = D3D12_TILED_RESOURCES_TIER_NOT_SUPPORTED;
    g_SamplerFeedbackTier = D3D12_SAMPLER_FEEDBACK_TIER_NOT_SUPPORTED;
    g_bVirtualTexturingSupported = false;
    if (g_Device != nullptr)
    {
        g_Device->Release();
        g_Device = nullptr;
    }
}
