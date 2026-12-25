#include "GameCore.h"
#include "CameraController.h"
#include "BufferManager.h"
#include "Camera.h"
#include "CommandContext.h"
#include "TemporalEffects.h"
#include "Reconstruction.h"
#include "EngineProfiling.h"
#include "MotionBlur.h"
#include "DepthOfField.h"
#include "PostEffects.h"
#include "SSAO.h"
#include "XeGTAO.h"
#include "SystemTime.h"
#include "TextRenderer.h"
#include "ParticleEffectManager.h"
#include "GameInput.h"
#include "glTF.h"
#include "Renderer.h"
#include "BfsIndirectDagCuller.h"
#include "VirtualShadowMap.h"
#include "CsmShadowBackend.h"
#include "ImGuiManager.h"
#include "Model.h"
#include "ModelLoader.h"
#include "LightingPolicy.h"
#include "SceneManifest.h"
#include "VirtualLightmapSystem.h"
#include "ProbeVolumeSystem.h"
#include "DeviceCaps.h"
#include "Display.h"
#include "LightManager.h"
#include "IBL.h"
#include "TextureConvert.h"
#include "ModelInstanceManager.h"
#include "HlodRuntimeManager.h"
#include "StaticHlodRenderer.h"
#include "GeometryStreaming.h"
#include "GpuMemory.h"
#include "TextureStreaming.h"
#include "imgui.h"
#include <chrono>
#include <algorithm>
#include <cmath>
#include <filesystem>
#include <system_error>
#include <wchar.h>

extern "C" {
	__declspec(dllexport) extern const UINT D3D12SDKVersion = 621; // Matches the Agility SDK version
	__declspec(dllexport) extern const char* D3D12SDKPath = ".\\D3D12\\";
}

using namespace GameCore;
using namespace Math;
using namespace Graphics;
using namespace std;

namespace
{
    constexpr uint32_t kSunStableShadowMapId = 1u;
    constexpr float kSunVsmFirstLevelExtent = 5.12f;
    BoolVar s_DisplayStreamingStats("Display Streaming Stats", true);
    std::string s_LastGpuMemDumpStatus = "None";

    bool ExecuteGpuMemoryDump(const std::filesystem::path& outputPath)
    {
        std::error_code ec;
        const std::filesystem::path absPath = std::filesystem::absolute(outputPath, ec);
        const std::filesystem::path finalPath = ec ? outputPath : absPath;

        if (!GpuMemory::DumpStatsJson(finalPath.wstring(), true))
        {
            s_LastGpuMemDumpStatus = "Failed: " + Utility::WideStringToUTF8(finalPath.filename().wstring());
            Utility::Print((L"[GpuMemory] Failed to write D3D12MA stats JSON: " + finalPath.wstring() + L"\n").c_str());
            return false;
        }

        const std::wstring pathStr = finalPath.wstring();
        const std::filesystem::path pngPath = std::filesystem::path(finalPath).replace_extension(L".png");
        s_LastGpuMemDumpStatus = "Saved: " + Utility::WideStringToUTF8(finalPath.filename().wstring());
        Utility::Print((L"[GpuMemory] Dumped D3D12MA stats JSON: " + pathStr + L"\n").c_str());
        Utility::Print((L"[GpuMemory] Visualize: python MiniEngine/Tools/GpuMemDumpVis/GpuMemDumpVis.py -o \"" +
            pngPath.wstring() + L"\" \"" + pathStr + L"\"\n").c_str());
        return true;
    }

    void TriggerGpuMemoryDump(void*)
    {
        const std::wstring filename = L"GpuMemDump_Frame" + std::to_wstring(Graphics::GetFrameCount()) + L".json";
        ExecuteGpuMemoryDump(std::filesystem::path(filename));
    }

    CallbackTrigger s_DumpGpuMemoryJson("Graphics/GPU Memory/Dump D3D12MA Stats JSON", TriggerGpuMemoryDump, nullptr);
    ReadOnlyVar s_LastGpuMemoryDump("Graphics/GPU Memory/Last Dump", []() { return s_LastGpuMemDumpStatus; });

    // Planckian locus (Kang et al. 2002) -> CIE XYZ -> Linear Rec.709, luminance-normalized.
    Vector3 ColorTemperatureToLinearRec709(float temperatureK)
    {
        const double T = std::clamp(static_cast<double>(temperatureK), 1667.0, 25000.0);
        const double invT = 1.0 / T;
        const double invT2 = invT * invT;
        const double invT3 = invT2 * invT;

        double x = 0.0;
        if (T <= 4000.0)
            x = -0.2661239e9 * invT3 - 0.2343589e6 * invT2 + 0.8776956e3 * invT + 0.179910;
        else
            x = -3.0258469e9 * invT3 + 2.1070379e6 * invT2 + 0.2226347e3 * invT + 0.240390;

        const double x2 = x * x;
        const double x3 = x2 * x;
        double y = 0.0;
        if (T <= 2222.0)
            y = -1.1063814 * x3 - 1.34811020 * x2 + 2.18555832 * x - 0.20219683;
        else if (T <= 4000.0)
            y = -0.9549476 * x3 - 1.37418593 * x2 + 2.09137015 * x - 0.16748867;
        else
            y = 3.0817580 * x3 - 5.87338670 * x2 + 3.75112997 * x - 0.37001483;

        const double X = x / y;
        const double Y = 1.0;
        const double Z = (1.0 - x - y) / y;

        float r = std::max(0.0f, static_cast<float>( 3.2404542 * X - 1.5371385 * Y - 0.4985314 * Z));
        float g = std::max(0.0f, static_cast<float>(-0.9692660 * X + 1.8760108 * Y + 0.0415560 * Z));
        float b = std::max(0.0f, static_cast<float>( 0.0556434 * X - 0.2040259 * Y + 1.0572252 * Z));

        const float luma = 0.2126f * r + 0.7152f * g + 0.0722f * b;
        if (luma > 1e-6f)
        {
            const float invLuma = 1.0f / luma;
            r *= invLuma;
            g *= invLuma;
            b *= invLuma;
        }
        return Vector3(r, g, b);
    }
}

class SceneViewer : public GameCore::IGameApp
{
public:

    SceneViewer()
    {
    }

    virtual void Startup( void ) override;
    virtual void Cleanup( void ) override;

    virtual void Update( float deltaT ) override;
    virtual void RenderScene( void ) override;
    virtual void RenderUI( class GraphicsContext& ) override;
    virtual bool IsDone( void ) override;
    PixelSize GetReconstructionRenderSize(PixelSize outputSize) override
    {
        return Reconstruction::PrepareFrame(outputSize, Renderer::IsDiscreteDebugView());
    }
    TemporalEffects::Mode GetTemporalMode() const override { return Reconstruction::GetStatus().actualMode; }
    void ReloadModel( const std::wstring& filePath, bool useOrbit, uint32_t instanceCount = 1 );
    void QueueModelReload( const std::wstring& filePath, bool useOrbit );
    void QueueIblChange( int setIdx ) { m_IblChangePending = true; m_PendingIblIndex = setIdx; }
    void ApplyLightingPolicy();
    void SyncSunParamsToManifest();

private:
	Camera m_PrevCamera;
	Camera m_Camera;
    Renderer::ViewConstants m_PreviousView;
    bool m_HasPreviousFrame = false;
    bool m_UsingglTFCamera = false;
    float m_CameraCutDistance = 1.0f;
    unique_ptr<CameraController> m_CameraController;

    D3D12_VIEWPORT m_MainViewport;
    D3D12_RECT m_MainScissor;

    float m_PreviousSunOrientation = 0.0f;
    float m_PreviousSunInclination = 0.0f;
    uint32_t m_SunVsmAddressGeneration = 0;
    bool m_HasSunVsmAddressGeneration = false;

    bool m_ShowLoadingUI = false;
    bool m_LoadPending = false;
    int m_LoadDelayFrames = 0;
    bool m_PendingUseOrbit = false;
    std::wstring m_PendingModelPath;
    bool m_IblChangePending = false;
    int m_PendingIblIndex = -1;
    std::wstring m_AutoDumpGpuMemPath;
    uint32_t m_AutoDumpGpuMemDelayFrames = 0;

    GpuMemory::MemorySnapshot m_CachedGpuMemSnapshot{};
    Graphics::VideoMemoryInfo m_CachedVideoMemInfo{};
    Graphics::VideoMemoryPressure m_CachedVideoMemPressure = Graphics::VideoMemoryPressure::Ample;
    std::chrono::steady_clock::time_point m_LastGpuMemSnapshotTime{};
    bool m_HasGpuMemSnapshot = false;

    bool m_PrebuiltOnly = false;
    std::wstring m_CurrentAssetPath;
    std::string m_CurrentMiniAssetHash;
    Renderer::LightingPolicy m_LightingPolicy;
    Renderer::SceneManifest m_Manifest;
    Renderer::VirtualLightmapSystem m_VirtualLightmapSystem;
    Renderer::ProbeVolumeSystem m_ProbeVolumeSystem;
    bool m_HasManifest = false;
    Renderer::LightingMode m_LastLoggedLightingMode = Renderer::LightingMode::DynamicFallback;
    bool m_HasLoggedLightingMode = false;
    uint32_t m_SmokeFramesTarget = 0;
    uint32_t m_RenderedFrames = 0;
    std::chrono::steady_clock::time_point m_SmokeStartTime{};

    uint32_t m_BenchWarmupFrames = 20u;
    uint32_t m_BenchMeasureFrames = 0u;
    std::string m_BenchCameraMode = "static";
    bool m_BenchCameraWalk = false;
    bool m_BenchCameraCourtyard = false;
    bool m_HasCliCameraEye = false;
    bool m_HasCliCameraAt = false;
    Vector3 m_CliCameraEye = Vector3(kZero);
    Vector3 m_CliCameraAt = Vector3(kZero);
    float m_BenchWalkTime = 0.0f;
    Vector3 m_BenchInitialEye = Vector3(kZero);
    Vector3 m_BenchInitialForward = Vector3(0.0f, 0.0f, -1.0f);
    Vector3 m_BenchInitialRight = Vector3(1.0f, 0.0f, 0.0f);
    bool m_HasBenchInitialPose = false;
    std::chrono::steady_clock::time_point m_LastBenchFrameEnd{};
    bool m_HasLastBenchFrameEnd = false;
    std::vector<float> m_BenchTotalGpuMs;
    std::vector<float> m_BenchMainRenderMs;
    std::vector<float> m_BenchRenderVisMs;
    std::vector<float> m_BenchVisPass0Ms;
    std::vector<float> m_BenchVisPass1Ms;
    std::vector<float> m_BenchResolveMs;
    std::vector<float> m_BenchWallMs;
};

namespace
{
    void ComputeMeanAndP95(const std::vector<float>& samples, float& outMean, float& outP95)
    {
        if (samples.empty())
        {
            outMean = 0.0f;
            outP95 = 0.0f;
            return;
        }
        double sum = 0.0;
        for (float v : samples)
            sum += static_cast<double>(v);
        outMean = static_cast<float>(sum / static_cast<double>(samples.size()));

        std::vector<float> sorted = samples;
        std::sort(sorted.begin(), sorted.end());
        const size_t idx = std::min(
            sorted.size() - 1u,
            static_cast<size_t>(std::ceil(static_cast<double>(sorted.size()) * 0.95)) - 1u);
        outP95 = sorted[idx];
    }
}

int wmain(int /*argc*/, wchar_t** /*argv*/)
{
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    std::setvbuf(stderr, nullptr, _IONBF, 0);
    return GameCore::RunApplication(SceneViewer(), L"SceneViewer", GetModuleHandle(nullptr), SW_SHOWDEFAULT);
}

static const char* kLightingModeLabels[] = { "Baked", "Hybrid", "DynamicFallback" };
EnumVar g_LightingMode("Viewer/Lighting/Lighting Mode", static_cast<int32_t>(Renderer::LightingMode::Hybrid), 3, kLightingModeLabels);
BoolVar g_EnableSunLight("Viewer/Lighting/Enable Sun Light", true);
ExpVar g_SunLightIntensity("Viewer/Lighting/Sun Light Intensity", 12.0f, -5.0f, 20.0f, 0.1f); // unit: lx
NumVar g_SunColorTemperatureK("Viewer/Lighting/Sun Color Temperature (K)", 5600.0f, 2000.0f, 12000.0f, 100.0f);
NumVar g_SunOrientation("Viewer/Lighting/Sun Orientation", -0.5f, -100.0f, 100.0f, 0.1f );
NumVar g_SunInclination("Viewer/Lighting/Sun Inclination", 0.75f, 0.0f, 1.0f, 0.01f);
NumVar g_SunAngularDiameter("Viewer/Lighting/Sun Angular Diameter", 0.5357f, 0.0f, 5.0f, 0.01f);
BoolVar g_EnableSunVsmSampling("Viewer/Lighting/Enable Sun VSM Sampling", true);
BoolVar g_InvalidateSunVsmCache("Viewer/Lighting/Invalidate VSM Cache", false);
//NumVar g_SunLightSize("Viewer/Lighting/Sun Light Size", 0.5f, 0.0f, 2.0f, 0.1f);
BoolVar g_UseglTFCamera("Camera/Use glTF Camera", false);
BoolVar g_LockCamera("Camera/Lock Camera", false);
BoolVar g_PauseAnimations("Application/Pause Animations", false);

void ChangeIBLSet(EngineVar::ActionType);
void ChangeIBLBias(EngineVar::ActionType);
void ChangeGltfSet(EngineVar::ActionType);

//DynamicEnumVar g_IBLSet("Viewer/Lighting/Environment", ChangeIBLSet)ModelInstanceManager;
std::vector<std::pair<TextureRef, TextureRef>> g_IBLTextures;
//NumVar g_IBLBias("Viewer/Lighting/Gloss Reduction", 2.0f, 0.0f, 10.0f, 1.0f, ChangeIBLBias);

std::vector<TextureRef> g_IBLHDRITextures;
DynamicEnumVar g_IBLSet("Application/IBL", ChangeIBLSet);

DynamicEnumVar g_GltfSet("Application/GLTF", ChangeGltfSet);
std::vector<std::wstring> g_GltfFiles;
static bool g_ForceRebuild = false;
static SceneViewer* g_SceneViewer = nullptr;

CallbackTrigger g_SyncSunToManifest("Viewer/Lighting/Sync Sun To Manifest", [](void*)
{
    if (g_SceneViewer != nullptr)
        g_SceneViewer->SyncSunParamsToManifest();
});

void ChangeIBLSet(EngineVar::ActionType)
{
    if (g_SceneViewer != nullptr)
        g_SceneViewer->QueueIblChange(g_IBLSet - 1);
}

void ChangeIBLBias(EngineVar::ActionType)
{
    //Renderer::SetIBLBias(g_IBLBias);
}

void ChangeGltfSet(EngineVar::ActionType)
{
    if (g_SceneViewer == nullptr)
        return;

    int setIdx = g_GltfSet - 1;
    if (setIdx < 0)
    {
        g_SceneViewer->QueueModelReload(L"Assets/bunny/bunny.gltf", false);
        return;
    }

    if (setIdx >= (int)g_GltfFiles.size())
        return;

    g_SceneViewer->QueueModelReload(g_GltfFiles[setIdx], false);
}

namespace
{
    bool DirectoryExists(const std::filesystem::path& path)
    {
        std::error_code ec;
        return std::filesystem::exists(path, ec) && std::filesystem::is_directory(path, ec);
    }

    bool IsSceneViewerResourceRoot(const std::filesystem::path& path)
    {
        return DirectoryExists(path / L"Assets") && DirectoryExists(path / L"Textures" / L"HDRIs");
    }

    void EnsureSceneViewerResourceRoot()
    {
        wchar_t cwdBuffer[MAX_PATH] = {};
        GetCurrentDirectoryW(_countof(cwdBuffer), cwdBuffer);
        std::filesystem::path cwd(cwdBuffer);
        if (IsSceneViewerResourceRoot(cwd))
        {
            Utility::Printf("Resource root: %ws\n", cwd.c_str());
            return;
        }

        wchar_t modulePath[MAX_PATH] = {};
        DWORD modulePathLen = GetModuleFileNameW(nullptr, modulePath, _countof(modulePath));
        if (modulePathLen == 0 || modulePathLen >= _countof(modulePath))
        {
            Utility::Printf("Warning: Unable to query executable path for resource root detection.\n");
            return;
        }

        const std::filesystem::path exeDir = std::filesystem::path(modulePath).parent_path();
        std::vector<std::filesystem::path> candidates;

        for (std::filesystem::path probe = exeDir;;)
        {
            candidates.push_back(probe);
            candidates.push_back(probe / L"SceneViewer");
            candidates.push_back(probe / L"MiniEngine" / L"SceneViewer");

            std::filesystem::path parent = probe.parent_path();
            if (parent == probe)
                break;
            probe = parent;
        }

        for (const std::filesystem::path& candidate : candidates)
        {
            if (!IsSceneViewerResourceRoot(candidate))
                continue;

            std::error_code ec;
            std::filesystem::path normalized = std::filesystem::weakly_canonical(candidate, ec);
            const std::wstring target = ec ? candidate.wstring() : normalized.wstring();
            if (SetCurrentDirectoryW(target.c_str()))
            {
                Utility::Printf("Resource root: %ws\n", target.c_str());
            }
            else
            {
                Utility::Printf("Warning: Failed to switch working directory to %ws\n", target.c_str());
            }
            return;
        }

        Utility::Printf("Warning: SceneViewer resource root not found. cwd=%ws exeDir=%ws\n", cwd.c_str(), exeDir.c_str());
    }
}

void LoadIBLHDRITextures()
{
    Utility::Printf("Loading IBL hdri environment maps\n");

    g_IBLSet.AddEnum(L"None");

    WIN32_FIND_DATA ffd;
    HANDLE hFind = FindFirstFile(L"Textures/HDRIs/*.hdr", &ffd);

    if (hFind != INVALID_HANDLE_VALUE) do
    {
        if (ffd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)
            continue;

        std::wstring baseFile = ffd.cFileName;
		CompileTextureOnDemand(L"Textures/HDRIs/" + baseFile, TexConversionFlags::kQualityBC);
    }
    while (FindNextFile(hFind, &ffd) != 0);


    hFind = FindFirstFile(L"Textures/HDRIs/*.dds", &ffd);
	if (hFind != INVALID_HANDLE_VALUE) do
	{
		if (ffd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)
			continue;

		std::wstring baseFile = ffd.cFileName;
        TextureRef hdriTex = TextureManager::LoadDDSFromFile(L"Textures/HDRIs/" + baseFile);
		if (hdriTex.IsValid())
		{
			g_IBLHDRITextures.push_back(hdriTex);
			g_IBLSet.AddEnum(baseFile);
		}
	} while (FindNextFile(hFind, &ffd) != 0);

    FindClose(hFind);

    if (g_IBLHDRITextures.size() > 0)
		g_IBLSet.Increment();

    Utility::Printf("Found %u IBL hdri environment map \n", g_IBLHDRITextures.size());
}

void CollectGltfFiles(const std::wstring& rootPath, const std::wstring& relativePath)
{
    std::wstring searchPath = rootPath;
    if (!relativePath.empty())
        searchPath += L"\\" + relativePath;
    searchPath += L"\\*";

    WIN32_FIND_DATA ffd;
    HANDLE hFind = FindFirstFile(searchPath.c_str(), &ffd);
    if (hFind == INVALID_HANDLE_VALUE)
        return;

    do
    {
        if (ffd.cFileName[0] == L'.')
            continue;

        if (ffd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)
        {
            std::wstring subPath = relativePath.empty() ? ffd.cFileName : relativePath + L"\\" + ffd.cFileName;
            CollectGltfFiles(rootPath, subPath);
            continue;
        }

        const wchar_t* ext = wcsrchr(ffd.cFileName, L'.');
        if (ext == nullptr || _wcsicmp(ext, L".gltf") != 0)
            continue;

        std::wstring relPath = relativePath.empty() ? ffd.cFileName : relativePath + L"\\" + ffd.cFileName;
        std::wstring displayPath = relPath;
        std::replace(displayPath.begin(), displayPath.end(), L'\\', L'/');

        g_GltfFiles.push_back(rootPath + L"\\" + relPath);
        g_GltfSet.AddEnum(displayPath);
    } while (FindNextFile(hFind, &ffd) != 0);

    FindClose(hFind);
}

void LoadGltfFiles()
{
    Utility::Printf("Loading glTF files under Assets\n");

    g_GltfFiles.clear();
    g_GltfSet.AddEnum(L"Default");

    CollectGltfFiles(L"Assets", L"");

    Utility::Printf("Found %u glTF files under Assets\n", (uint32_t)g_GltfFiles.size());
}

void SceneViewer::SyncSunParamsToManifest()
{
    if (!m_HasManifest)
        return;

    Vector3 dir = m_Manifest.BakedSunDirection;
    const float lenSq = static_cast<float>(LengthSquare(dir));
    if (lenSq <= 1e-8f)
        return;
    dir = dir * (1.0f / std::sqrt(lenSq));
    if (static_cast<float>(dir.GetY()) < 0.0f)
        dir = -dir;

    const float sinPhi = std::clamp(static_cast<float>(dir.GetY()), 0.0f, 1.0f);
    const float inclination = std::clamp(std::asinf(sinPhi) / (3.14159265f * 0.5f), 0.0f, 1.0f);
    const float orientation = std::atan2f(static_cast<float>(dir.GetZ()), static_cast<float>(dir.GetX()));

    g_SunOrientation = orientation;
    g_SunInclination = inclination;
    g_SunAngularDiameter = m_Manifest.BakedSunAngularDiameter;
    m_HasLoggedLightingMode = false;
}

void SceneViewer::ApplyLightingPolicy()
{
    const float sunOrientation = g_SunOrientation;
    const float sunInclination = g_SunInclination;
    const float costheta = cosf(sunOrientation);
    const float sintheta = sinf(sunOrientation);
    const float cosphi = cosf(sunInclination * 3.14159f * 0.5f);
    const float sinphi = sinf(sunInclination * 3.14159f * 0.5f);

    Renderer::DirectionalSunParams sunParams;
    sunParams.Direction = Normalize(Vector3(costheta * cosphi, sinphi, sintheta * cosphi));
    sunParams.Color = ColorTemperatureToLinearRec709(g_SunColorTemperatureK);
    sunParams.Intensity = g_SunLightIntensity;
    sunParams.AngularDiameterDeg = g_SunAngularDiameter;

    const int32_t selectedIdx = std::clamp(static_cast<int32_t>(g_LightingMode), 0, 2);
    m_LightingPolicy.SetMode(static_cast<Renderer::LightingMode>(selectedIdx));

    const Renderer::LightingMode effectiveMode = m_LightingPolicy.ResolveMode(
        Graphics::GetDeviceCaps(),
        m_HasManifest ? &m_Manifest : nullptr,
        sunParams,
        m_CurrentMiniAssetHash);

    if (!m_HasLoggedLightingMode || m_LastLoggedLightingMode != effectiveMode)
    {
        m_HasLoggedLightingMode = true;
        m_LastLoggedLightingMode = effectiveMode;
        Renderer::ConfigureBackends(Graphics::GetDeviceCaps(), m_LightingPolicy);
        Utility::Printf(
            "LightingPolicy: requested=%s effective=%s%s%s\n",
            Renderer::LightingModeToString(m_LightingPolicy.GetRequestedMode()),
            Renderer::LightingModeToString(effectiveMode),
            m_LightingPolicy.FallbackReason.empty() ? "" : " reason=",
            m_LightingPolicy.FallbackReason.c_str());
    }

    Renderer::SetActiveBakedGiSystems(
        m_VirtualLightmapSystem.IsLoaded() ? &m_VirtualLightmapSystem : nullptr,
        m_ProbeVolumeSystem.IsLoaded() ? &m_ProbeVolumeSystem : nullptr,
        &m_LightingPolicy);

    if (m_LightingPolicy.RequiresPsoRebuild())
    {
        m_LightingPolicy.ClearPsoRebuildFlag();
    }
}

void SceneViewer::ReloadModel(const std::wstring& filePath, bool useOrbit, uint32_t instanceCount)
{
    const std::wstring miniPath = Utility::RemoveExtension(filePath) + L".mini";
    if (m_PrebuiltOnly)
    {
        std::error_code ec;
        if (!std::filesystem::exists(miniPath, ec))
        {
            Utility::Printf("Error: -prebuiltOnly set but prebuilt .mini cache is missing: %ws\n", miniPath.c_str());
            return;
        }
    }

    if (Graphics::GetDeviceCaps().Tier != Graphics::FeatureTier::Compatibility &&
        Graphics::GetDeviceCaps().MeshShaderSupported)
    {
        GraphicsContext& resetContext = GraphicsContext::Begin(L"Reset VSM");
        Renderer::VirtualShadowMap::Reset(resetContext);
        resetContext.Finish(true);
    }

    // Release the streaming handle before LoadModel can rebuild the same cache.
    if (ModelInstanceManager::GetNumModelInstances() > 0)
        ModelInstanceManager::Cleanup();

    m_HasPreviousFrame = false;
    m_HasGpuMemSnapshot = false;
    PostEffects::ResetExposureAdaptation();
    TemporalEffects::InvalidateHistory(TemporalEffects::ResetReason::SceneReloaded);
    const bool forceRebuild = m_PrebuiltOnly ? false : g_ForceRebuild;
    auto model = Renderer::LoadModel(filePath, forceRebuild);
    if (model == nullptr)
    {
        Utility::Printf("Error: Failed to load model %ws\n", filePath.c_str());
        return;
    }

    m_CurrentAssetPath = filePath;
    m_CurrentMiniAssetHash = Renderer::SceneManifest::ComputeFileQuickHash(miniPath);
    const std::wstring manifestPath = Renderer::SceneManifest::GetDefaultManifestPathForAsset(filePath);
    m_HasManifest = m_Manifest.LoadFromJson(manifestPath);
    Renderer::SetActiveBakedGiSystems(nullptr, nullptr, &m_LightingPolicy);
    m_VirtualLightmapSystem.Shutdown();
    m_ProbeVolumeSystem.Shutdown();
    if (m_HasManifest)
    {
        SyncSunParamsToManifest();
        const std::wstring vlmPath = Utility::RemoveExtension(filePath) + L".vlm.nyxvt";
        const std::wstring probePath = Utility::RemoveExtension(filePath) + L".probes.bin";
        if (std::filesystem::exists(vlmPath))
            m_VirtualLightmapSystem.LoadBakedLightArchive(vlmPath, m_Manifest);
        if (std::filesystem::exists(probePath))
            m_ProbeVolumeSystem.LoadProbeArchive(probePath);
    }
    m_HasLoggedLightingMode = false;
    ApplyLightingPolicy();

    if (!ModelInstanceManager::Initialize(model, instanceCount))
    {
        Utility::Printf(L"Error: model initialization failed: %ls\n", filePath.c_str());
        return;
    }
    const Vector3 sceneCenter = ModelInstanceManager::GetInstanceDistributionCenter();
    const Vector3 sceneHalfExtents = ModelInstanceManager::GetInstanceDistributionHalfExtents();
    const float sceneRadius = std::max(ModelInstanceManager::GetInstanceDistributionRadius() * 0.1f, 0.01f);
    m_CameraCutDistance = std::max(sceneRadius, 1.0f);
    //const float lightExtent = std::max(ModelInstanceManager::GetInstanceDistributionRadius() * 0.25f, 5.0f);
    //const Vector3 lightHalfExtents = Max(sceneHalfExtents, Vector3(lightExtent));
    //Lighting::CreateRandomLights(sceneCenter - lightHalfExtents, sceneCenter + lightHalfExtents);

    const float halfX = std::max(static_cast<float>(sceneHalfExtents.GetX()), 5.f);
    const float halfZ = std::max(static_cast<float>(sceneHalfExtents.GetZ()), 5.f);
    const Vector3 cornerCenter = sceneCenter + Vector3(halfX, 0.0f, halfZ);
    Vector3 eye = cornerCenter + std::max((float)model->m_BoundingSphere.GetRadius()* 0.4f, 5.f) * Normalize(Vector3(0.5f, 0.2f, 0.0f));
    Vector3 lookAt = sceneCenter;
    if (m_BenchCameraCourtyard)
    {
        const float halfY = std::max(static_cast<float>(sceneHalfExtents.GetY()), 2.0f);
        if (halfX >= halfZ)
        {
            eye = sceneCenter + Vector3(halfX * 0.28f, halfY * 0.12f, 0.0f);
            lookAt = sceneCenter + Vector3(-halfX * 0.20f, halfY * 0.08f, 0.0f);
        }
        else
        {
            eye = sceneCenter + Vector3(0.0f, halfY * 0.12f, halfZ * 0.28f);
            lookAt = sceneCenter + Vector3(0.0f, halfY * 0.08f, -halfZ * 0.20f);
        }
    }
    if (m_HasCliCameraEye)
        eye = m_CliCameraEye;
    if (m_HasCliCameraAt)
        lookAt = m_CliCameraAt;
    m_Camera.SetEyeAtUp(eye, lookAt, Vector3(kYUnitVector));
    m_BenchInitialEye = eye;
    Vector3 initFwd = m_Camera.GetForwardVec();
    Vector3 flatFwd(initFwd.GetX(), 0.0f, initFwd.GetZ());
    if (Length(flatFwd) > 1e-4f)
        m_BenchInitialForward = Normalize(flatFwd);
    else
        m_BenchInitialForward = Vector3(0.0f, 0.0f, -1.0f);
    m_BenchInitialRight = Normalize(Cross(m_BenchInitialForward, Vector3(kYUnitVector)));
    m_HasBenchInitialPose = true;
    m_BenchWalkTime = 0.0f;

    const float farClip = std::clamp(ModelInstanceManager::GetInstanceDistributionRadius(), 1000.0f, 100000.0f);
    m_Camera.SetZRange(0.01f, farClip);

    if (useOrbit)
    {
        m_CameraController.reset(new OrbitCamera(m_Camera, BoundingSphere(sceneCenter, sceneRadius), Vector3(kYUnitVector)));
    }
    else
    {
        FlyingFPSCamera* flyingCamera = new FlyingFPSCamera(m_Camera, Vector3(kYUnitVector));
        const float cameraMoveSpeed = std::max(sceneRadius * 0.2f, 0.1f);
        flyingCamera->SetMoveSpeed(cameraMoveSpeed);
        flyingCamera->SetStrafeSpeed(cameraMoveSpeed);
        m_CameraController.reset(flyingCamera);
    }
}

void SceneViewer::QueueModelReload( const std::wstring& filePath, bool useOrbit )
{
    m_PendingModelPath = filePath;
    m_PendingUseOrbit = useOrbit;
    m_LoadPending = true;
    m_LoadDelayFrames = 1;
    m_ShowLoadingUI = true;
}

void SceneViewer::Startup( void )
{
    // Setup your data

    EnsureSceneViewerResourceRoot();
    {
        // Keep runtime on-demand texture encoding on parallel CPU so a D3D11 TDR cannot reset the D3D12 device.
        TextureCompressPolicy runtimeTexPolicy;
        runtimeTexPolicy.EncoderMode = TextureBcEncoderMode::CpuOnly;
        runtimeTexPolicy.Quality = TextureBcQuality::Fast;
        SetTextureCompressPolicy(runtimeTexPolicy);
    }
    Reconstruction::Initialize();

    const bool isCompatibility = (Graphics::GetDeviceCaps().Tier == Graphics::FeatureTier::Compatibility);
    MotionBlur::Enable = false;
    TemporalEffects::EnableTAA = !isCompatibility;
    XeGTAO::Enable = !isCompatibility;
    PostEffects::BloomEnable = true;
    PostEffects::HighQualityBloom = !isCompatibility;
    PostEffects::EnableAdaptation = true;

    g_SceneViewer = this;
    
    Renderer::Initialize();
    {
        int nodeHzbOverride = -1;
        int meshletHzbOverride = -1;
        int debugStatsOverride = -1;
        int lodBeforeHzbOverride = -1;
        int pass1MaskOverride = -1;
        int tieredCullOverride = -1;
        uint32_t cliVal = 0u;
        if (CommandLineArgs::GetInteger(L"nodeHzb", cliVal))
            nodeHzbOverride = (cliVal != 0u) ? 1 : 0;
        if (CommandLineArgs::GetInteger(L"meshletHzb", cliVal))
            meshletHzbOverride = (cliVal != 0u) ? 1 : 0;
        if (CommandLineArgs::GetInteger(L"debugStats", cliVal))
            debugStatsOverride = (cliVal != 0u) ? 1 : 0;
        if (CommandLineArgs::GetInteger(L"lodBeforeHzb", cliVal))
            lodBeforeHzbOverride = (cliVal != 0u) ? 1 : 0;
        if (CommandLineArgs::GetInteger(L"pass1Mask", cliVal))
            pass1MaskOverride = (cliVal != 0u) ? 1 : 0;
        if (CommandLineArgs::GetInteger(L"tieredCull", cliVal))
            tieredCullOverride = (cliVal != 0u) ? 1 : 0;
        Renderer::BfsIndirectDagCuller::SetCliOverrides(
            nodeHzbOverride, meshletHzbOverride, debugStatsOverride, lodBeforeHzbOverride, pass1MaskOverride, tieredCullOverride);
    }
    ApplyLightingPolicy();

    LoadIBLHDRITextures();

    if (g_IBLHDRITextures.size() > 0)
    {
        IBL::InitializeResources(g_IBLHDRITextures[0]);
    }
    else
    {
        IBL::InitializeResources(nullptr);
    }

    Renderer::SetIBLTextures();

    LoadGltfFiles();

    std::wstring gltfFileName;

    uint32_t rebuildValue;
    if (CommandLineArgs::GetInteger(L"rebuild", rebuildValue))
        g_ForceRebuild = rebuildValue != 0;
    else
        g_ForceRebuild = false;

    uint32_t prebuiltOnlyValue = 0;
    if (CommandLineArgs::GetInteger(L"prebuiltOnly", prebuiltOnlyValue))
        m_PrebuiltOnly = prebuiltOnlyValue != 0;

    uint32_t disableHlodValue = 0;
    if (CommandLineArgs::GetInteger(L"disableHlod", disableHlodValue) && disableHlodValue != 0u)
        HlodRuntimeManager::SetCliDisabled(true);

    uint32_t hlodBindlessValue = 0;
    if (CommandLineArgs::GetInteger(L"hlodBindless", hlodBindlessValue))
        StaticHlodRenderer::SetUseBindlessMaterials(hlodBindlessValue != 0u);

    uint32_t hlodBindlessOrmValue = 0;
    if (CommandLineArgs::GetInteger(L"hlodBindlessOrm", hlodBindlessOrmValue))
        StaticHlodRenderer::SetUseBindlessOrm(hlodBindlessOrmValue != 0u);

    std::wstring lightingModeArg;
    if (CommandLineArgs::GetString(L"lightingMode", lightingModeArg))
    {
        Renderer::LightingMode parsedMode = Renderer::LightingMode::Hybrid;
        if (Renderer::TryParseLightingMode(lightingModeArg, parsedMode))
        {
            g_LightingMode = static_cast<int32_t>(parsedMode);
            m_LightingPolicy.SetMode(parsedMode);
        }
    }

    uint32_t instanceCount = 1;
    if (CommandLineArgs::GetInteger(L"instances", instanceCount))
        instanceCount = std::clamp(instanceCount, 1u, 1000000u);

    if (CommandLineArgs::GetString(L"dumpGpuMem", m_AutoDumpGpuMemPath) && !m_AutoDumpGpuMemPath.empty())
        m_AutoDumpGpuMemDelayFrames = 10;

    uint32_t smokeFrames = 0;
    if (CommandLineArgs::GetInteger(L"smokeFrames", smokeFrames) && smokeFrames > 0u)
    {
        m_SmokeFramesTarget = smokeFrames;
        m_RenderedFrames = 0;
        m_SmokeStartTime = std::chrono::steady_clock::now();
    }

    uint32_t benchWarmup = 20u;
    if (CommandLineArgs::GetInteger(L"benchWarmup", benchWarmup))
        m_BenchWarmupFrames = benchWarmup;

    uint32_t benchFrames = 0u;
    if (CommandLineArgs::GetInteger(L"benchFrames", benchFrames) && benchFrames > 0u && m_SmokeFramesTarget == 0u)
    {
        m_BenchMeasureFrames = benchFrames;
        m_SmokeFramesTarget = m_BenchWarmupFrames + m_BenchMeasureFrames;
        m_RenderedFrames = 0u;
        m_SmokeStartTime = std::chrono::steady_clock::now();
        m_BenchTotalGpuMs.reserve(benchFrames);
        m_BenchMainRenderMs.reserve(benchFrames);
        m_BenchRenderVisMs.reserve(benchFrames);
        m_BenchVisPass0Ms.reserve(benchFrames);
        m_BenchVisPass1Ms.reserve(benchFrames);
        m_BenchResolveMs.reserve(benchFrames);
        m_BenchWallMs.reserve(benchFrames);
    }

    std::wstring benchCamArg;
    if (CommandLineArgs::GetString(L"benchCamera", benchCamArg))
    {
        std::wstring lower = benchCamArg;
        std::transform(lower.begin(), lower.end(), lower.begin(), ::towlower);
        m_BenchCameraWalk = (lower == L"walk");
        m_BenchCameraCourtyard = (lower == L"courtyard");
        m_BenchCameraMode = m_BenchCameraWalk ? "walk" : (m_BenchCameraCourtyard ? "courtyard" : "static");
    }

    auto parseVec3Arg = [](const wchar_t* argName, Vector3& outVec) -> bool
    {
        std::wstring str;
        if (!CommandLineArgs::GetString(argName, str) || str.empty())
            return false;
        float x = 0.0f, y = 0.0f, z = 0.0f;
        if (swscanf_s(str.c_str(), L"%f,%f,%f", &x, &y, &z) == 3)
        {
            outVec = Vector3(x, y, z);
            return true;
        }
        return false;
    };
    m_HasCliCameraEye = parseVec3Arg(L"cameraEye", m_CliCameraEye);
    m_HasCliCameraAt = parseVec3Arg(L"cameraAt", m_CliCameraAt);

    if (CommandLineArgs::GetString(L"model", gltfFileName))
        ReloadModel(gltfFileName, false, instanceCount);
    else
        ReloadModel(L"Assets/bunny/bunny.gltf", false, 10000);
}

void SceneViewer::Cleanup( void )
{
    Renderer::SetActiveBakedGiSystems(nullptr, nullptr, nullptr);
    m_VirtualLightmapSystem.Shutdown();
    m_ProbeVolumeSystem.Shutdown();
    Reconstruction::Shutdown();
    // Free up resources in an orderly fashion
	ModelInstanceManager::Cleanup();

    g_IBLTextures.clear();

    g_IBLHDRITextures.clear();
    g_GltfFiles.clear();
    g_SceneViewer = nullptr;

    IBL::Shutdown();
    Renderer::Shutdown();
    Lighting::Shutdown();
}

namespace Graphics
{
    extern EnumVar DebugZoom;
}

void SceneViewer::Update( float deltaT )
{
    ScopedTimer _prof(L"Update State");

    if (GameInput::IsFirstPressed(GameInput::kLShoulder))
        DebugZoom.Decrement();
    else if (GameInput::IsFirstPressed(GameInput::kRShoulder))
        DebugZoom.Increment();

    if (!ImGuiManager::WantsTextInput())
    {
        if (GameInput::IsFirstPressed(GameInput::kKey_f7))
            EngineProfiling::ToggleProfiler();
    }

    if (!ImGuiManager::WantsCaptureKeyboard())
    {
        if (GameInput::IsFirstPressed(GameInput::kKey_lbracket))
            Renderer::CycleViewMode(-1);
        else if (GameInput::IsFirstPressed(GameInput::kKey_rbracket))
            Renderer::CycleViewMode(+1);
        else if (GameInput::IsFirstPressed(GameInput::kKey_0))
            Renderer::SetViewMode(0u);
        else if (GameInput::IsFirstPressed(GameInput::kKey_f5))
        {
            const int32_t curMode = static_cast<int32_t>(g_LightingMode);
            g_LightingMode = (curMode + 1) % 3;
            ApplyLightingPolicy();
        }
        else if (GameInput::IsFirstPressed(GameInput::kKey_f6))
        {
            Lighting::ShowSh9ProbeSpheres.Bang();
        }
        else if (GameInput::IsFirstPressed(GameInput::kKey_f8))
        {
            Reconstruction::CycleToasterResolutionPreset();
        }
    }

    if (m_IblChangePending)
    {
        if (m_PendingIblIndex < 0 || m_PendingIblIndex >= static_cast<int>(g_IBLHDRITextures.size()))
            IBL::ChangeIBL(nullptr);
        else
            IBL::ChangeIBL(g_IBLHDRITextures[m_PendingIblIndex]);
        Renderer::SetIBLTextures();
        m_IblChangePending = false;
    }

    if (m_LoadPending)
    {
        if (m_LoadDelayFrames > 0)
        {
            --m_LoadDelayFrames;
        }
        else
        {
            ReloadModel(m_PendingModelPath, m_PendingUseOrbit);
            m_LoadPending = false;
            m_ShowLoadingUI = false;
        }
    }

    const size_t NumCameras = ModelInstanceManager::GetNumModelInstances() > 0
        ? ModelInstanceManager::GetModelInstance(0).GetNumCameras() : 0;
    const bool bUseglTFCamera = NumCameras > 0 && g_UseglTFCamera;
    if (bUseglTFCamera != m_UsingglTFCamera)
        TemporalEffects::InvalidateHistory(TemporalEffects::ResetReason::CameraCut);
    m_UsingglTFCamera = bUseglTFCamera;

    const FrameResolution& resolution = Display::GetFrameResolution();
    m_Camera.SetAspectRatio(static_cast<float>(resolution.outputSize.height) / resolution.outputSize.width);
    if (m_BenchMeasureFrames > 0u && m_HasBenchInitialPose)
    {
        if (m_CameraController) m_CameraController->ResetMomentum();
        if (m_BenchCameraWalk)
        {
            // Deterministic 5 m/s walk path (fixed 1/30 s step so A/B runs visit identical poses).
            m_BenchWalkTime += (1.0f / 30.0f);
            constexpr float kWalkSpeedMps = 5.0f;
            constexpr float kMaxExcursion = 15.0f;
            const float cycle = std::fmod(m_BenchWalkTime * kWalkSpeedMps, kMaxExcursion * 2.0f);
            const float fwdDist = (cycle <= kMaxExcursion) ? cycle : (kMaxExcursion * 2.0f - cycle);
            const float strafe = 2.0f * std::sin(m_BenchWalkTime * 0.7f);
            const float yawRad = (18.0f * 3.14159265f / 180.0f) * std::sin(m_BenchWalkTime * 0.55f);

            const Vector3 newEye = m_BenchInitialEye + m_BenchInitialForward * fwdDist + m_BenchInitialRight * strafe;
            const Vector3 lookDir = Normalize(
                m_BenchInitialForward * std::cos(yawRad) + m_BenchInitialRight * std::sin(yawRad));
            m_Camera.SetPosition(newEye);
            m_Camera.SetLookDirection(lookDir, Vector3(kYUnitVector));
        }
        m_Camera.Update();
    }
    else if (g_LockCamera)
    {
        if (m_CameraController) m_CameraController->ResetMomentum();
        m_Camera.Update();
    }
    else if (!bUseglTFCamera && m_CameraController)
        m_CameraController->Update(deltaT);

    GraphicsContext& gfxContext = GraphicsContext::Begin(L"Scene Update");

    // Freeze animation time while keeping transforms and GPU scene data up to date.
    ModelInstanceManager::Update(gfxContext, g_PauseAnimations ? 0.0f : deltaT);

    gfxContext.Finish();
    
	if (bUseglTFCamera && !g_LockCamera)
	{
		std::shared_ptr<Math::Camera> Camera = ModelInstanceManager::GetModelInstance(0).GetCameras()[0];
		m_Camera.SetFOV(Camera->GetFOV());
		m_Camera.SetZRange(Camera->GetNearClip(), Camera->GetFarClip());
		m_Camera.SetPosition(Camera->GetPosition());
		m_Camera.SetLookDirection(Camera->GetForwardVec(), Camera->GetUpVec());
		m_Camera.Update();
	}

    // Sample offsets are applied by RenderView's projection, never by the viewport.
    m_MainViewport.TopLeftX = m_MainViewport.TopLeftY = 0.0f;

    m_MainViewport.Width = (float)resolution.renderSize.width;
    m_MainViewport.Height = (float)resolution.renderSize.height;
    m_MainViewport.MinDepth = 0.0f;
    m_MainViewport.MaxDepth = 1.0f;

    m_MainScissor.left = 0;
    m_MainScissor.top = 0;
    m_MainScissor.right = (LONG)resolution.renderSize.width;
    m_MainScissor.bottom = (LONG)resolution.renderSize.height;

    GeometryStreaming::SetCameraPosition(m_Camera.GetPosition());
	GeometryStreaming::Update(TemporalEffects::GetFrameIndex());
}

void SceneViewer::RenderScene( void )
{
    if (m_MainViewport.Width <= 0.0f || m_MainViewport.Height <= 0.0f)
    {
        TemporalEffects::InvalidateHistory(TemporalEffects::ResetReason::RenderInterrupted);
        return;
    }
    GraphicsContext& gfxContext = GraphicsContext::Begin(L"Scene Render");
    if (ModelInstanceManager::GetNumModelInstances() == 0)
    {
        TemporalEffects::InvalidateHistory(TemporalEffects::ResetReason::RenderInterrupted);
        gfxContext.TransitionResource(g_SceneColorBuffer, D3D12_RESOURCE_STATE_RENDER_TARGET, true);
        gfxContext.ClearColor(g_SceneColorBuffer);
        gfxContext.Finish();
        Reconstruction::Render(false);
        return;
    }

    uint32_t FrameIndex = TemporalEffects::GetFrameIndexMod2();
    const D3D12_VIEWPORT& viewport = m_MainViewport;
    const D3D12_RECT& scissor = m_MainScissor;

    // Camera remains unjittered; retain matrices from the last submitted render view.
    Renderer::RenderView mainView;
    mainView.SetCamera(m_Camera);
    mainView.SetViewport(viewport);
    const FrameResolution& frameRes = Display::GetFrameResolution();
    const PixelSize lodSize = (Graphics::GetDeviceCaps().Tier == Graphics::FeatureTier::Compatibility)
        ? frameRes.renderSize
        : frameRes.outputSize;
    mainView.SetLodResolution(lodSize.width, lodSize.height);
    mainView.SetMaterialMipBias(Reconstruction::GetMaterialMipBias() + TextureStreaming::GetAdaptiveMipBias());
    mainView.SetScissor(scissor);
    mainView.SetHZBSize(Renderer::GetCurrentHZB());
    const auto& temporal = TemporalEffects::GetFrameState();
    mainView.SetTemporalJitter(temporal.jitter.x, temporal.jitter.y);

    auto resetReasons = TemporalEffects::ResetReason::None;
    if (m_HasPreviousFrame)
    {
        const Matrix4& projection = m_Camera.GetProjMatrix();
        const Matrix4& previousProjection = m_PrevCamera.GetProjMatrix();
        if (!DirectX::XMVector4Equal(projection.GetX(), previousProjection.GetX()) ||
            !DirectX::XMVector4Equal(projection.GetY(), previousProjection.GetY()) ||
            !DirectX::XMVector4Equal(projection.GetZ(), previousProjection.GetZ()) ||
            !DirectX::XMVector4Equal(projection.GetW(), previousProjection.GetW()))
            resetReasons = resetReasons | TemporalEffects::ResetReason::ProjectionChanged;
        if (static_cast<float>(Length(m_Camera.GetPosition() - m_PrevCamera.GetPosition())) > m_CameraCutDistance ||
            static_cast<float>(Dot(m_Camera.GetForwardVec(), m_PrevCamera.GetForwardVec())) < 0.5f ||
            static_cast<float>(Dot(m_Camera.GetUpVec(), m_PrevCamera.GetUpVec())) < 0.5f)
            resetReasons = resetReasons | TemporalEffects::ResetReason::CameraCut;
    }
    else
        resetReasons = resetReasons | TemporalEffects::ResetReason::FirstFrame;
    const bool historyValid = TemporalEffects::PrepareFrame(gfxContext, resetReasons);
    mainView.SetPreviousView(historyValid ? &m_PreviousView : nullptr);
    const Renderer::ViewConstants& viewConstants = mainView.GetConstants();
    const float jitterDeltaX = temporal.previousJitter.x - temporal.jitter.x;
    const float jitterDeltaY = temporal.previousJitter.y - temporal.jitter.y;

    ParticleEffectManager::Update(gfxContext.GetComputeContext(), Graphics::GetFrameTime());

    // gfxContext.TransitionResource(g_SceneColorBuffer, D3D12_RESOURCE_STATE_RENDER_TARGET, true);
    // gfxContext.ClearColor(g_SceneColorBuffer);
    // gfxContext.SetRenderTarget(g_SceneColorBuffer.GetRTV());
    // gfxContext.SetViewportAndScissor(0, 0, g_SceneColorBuffer.GetWidth(), g_SceneColorBuffer.GetHeight());

    // Rendering something
    if (ModelInstanceManager::GetNumModelInstances() > 0)
    {
        ApplyLightingPolicy();
        IBL::Precompute(gfxContext);
        
         // Update global constants
        const float sunOrientation = g_SunOrientation;
        const float sunInclination = g_SunInclination;
        float costheta = cosf(sunOrientation);
        float sintheta = sinf(sunOrientation);
        float cosphi = cosf(sunInclination * 3.14159f * 0.5f);
        float sinphi = sinf(sunInclination * 3.14159f * 0.5f);

        Vector3 SunDirection = Normalize(Vector3( costheta * cosphi, sinphi, sintheta * cosphi ));

        // Retain the azimuth to keep the light basis continuous at the poles.
        const Vector3 sunRight(sintheta, 0.0f, -costheta);
        const Vector3 sunUp = Cross(SunDirection, sunRight);

        uint32_t tileCountX = Math::DivideByMultiple(g_SceneColorBuffer.GetWidth(), Lighting::LightGridDim);
        uint32_t tileCountY = Math::DivideByMultiple(g_SceneColorBuffer.GetHeight(), Lighting::LightGridDim);

        const bool useVsm =
            Graphics::GetDeviceCaps().Tier != Graphics::FeatureTier::Compatibility &&
            Graphics::GetDeviceCaps().MeshShaderSupported;
        const bool enableSunLight = g_EnableSunLight;
        Renderer::FrameConstants frameConstants;
        frameConstants.EnableSunVsmSampling = (useVsm && enableSunLight && g_EnableSunVsmSampling) ? 1u : 0u;
        TextureStreaming::UpdateSceneStreaming(gfxContext);
        if (useVsm)
        {
            Renderer::VirtualShadowMap::BeginFrame();

            Renderer::VirtualShadowMap::DirectionalVsmClipmapDesc vsmClipmapDesc;
            vsmClipmapDesc.WorldToLightRotation = Transpose(Matrix3(sunRight, sunUp, SunDirection));
            vsmClipmapDesc.OriginWS = m_Camera.GetPosition();
            vsmClipmapDesc.FirstLevelExtent = kSunVsmFirstLevelExtent;
            vsmClipmapDesc.LevelCount = Renderer::VirtualShadowMap::kMaxDirectionalClipmapLevels;
            vsmClipmapDesc.LightAngularRadiusTan = std::tanf(
                0.5f * g_SunAngularDiameter * DirectX::XM_PI / 180.0f);
            vsmClipmapDesc.StableShadowMapId = kSunStableShadowMapId;
            if (!m_HasSunVsmAddressGeneration || sunOrientation != m_PreviousSunOrientation ||
                sunInclination != m_PreviousSunInclination)
            {
                ++m_SunVsmAddressGeneration;
                m_PreviousSunOrientation = sunOrientation;
                m_PreviousSunInclination = sunInclination;
                m_HasSunVsmAddressGeneration = true;
            }
            vsmClipmapDesc.AddressGeneration = m_SunVsmAddressGeneration;
            frameConstants.SunVsmClipmapId = Renderer::VirtualShadowMap::AddDirectionalClipmap(vsmClipmapDesc, mainView);
            for (const SceneObjectUpdate& update : ModelInstanceManager::GetSceneObjectUpdates())
            {
                Renderer::VirtualShadowMap::QueueInvalidationBounds(update.PreviousBoundsWS);
                if (!DirectX::XMVector3Equal(update.PreviousBoundsWS.GetMin(), update.CurrentBoundsWS.GetMin()) ||
                    !DirectX::XMVector3Equal(update.PreviousBoundsWS.GetMax(), update.CurrentBoundsWS.GetMax()))
                {
                    Renderer::VirtualShadowMap::QueueInvalidationBounds(update.CurrentBoundsWS);
                }
            }
            if (g_InvalidateSunVsmCache &&
                frameConstants.SunVsmClipmapId != Renderer::VirtualShadowMap::kInvalidViewId)
            {
                Renderer::VirtualShadowMap::MarkClipmapDirty(frameConstants.SunVsmClipmapId);
                g_InvalidateSunVsmCache = false;
            }
        }
        else
        {
            frameConstants.SunVsmClipmapId = Renderer::VirtualShadowMap::kInvalidViewId;
        }
        frameConstants.SunDirection = SunDirection;
        frameConstants.SunIntensity = enableSunLight
            ? ColorTemperatureToLinearRec709(g_SunColorTemperatureK) * Scalar(g_SunLightIntensity)
            : Vector3(kZero);
        frameConstants.InvTileDim = Vector4(
            1.0f / Lighting::LightGridDim,
            1.0f / Lighting::LightGridDim,
            0.0f,
            0.0f);
        frameConstants.TileCount[0] = tileCountX;
        frameConstants.TileCount[1] = tileCountY;
        frameConstants.TileCount[2] = 0;
        frameConstants.TileCount[3] = 0;
        frameConstants.FirstLightIndex[0] = Lighting::m_FirstConeLight;
        frameConstants.FirstLightIndex[1] = Lighting::m_FirstConeShadowedLight;
        frameConstants.FirstLightIndex[2] = 0;
        frameConstants.FirstLightIndex[3] = 0;
        frameConstants.FrameIndexMod2 = TemporalEffects::GetFrameIndexMod2();
        frameConstants.IBLLutTextureSize = IBL::g_IBLLutSize;
        frameConstants.IBLSpecularLDMapMipCount = IBL::g_IBLSpecularLDMapMipCount;
        frameConstants.BindlessResourcesBaseIndex = Renderer::GetBindlessResourcesBaseOffset();

        // Begin rendering depth
        gfxContext.TransitionResource(g_SceneDepthBuffer, D3D12_RESOURCE_STATE_DEPTH_WRITE, true);
        gfxContext.ClearDepth(g_SceneDepthBuffer);

        {
            Renderer::UpdateGlobalDescriptors();
            HlodRuntimeManager::Update(gfxContext, m_Camera.GetPosition());

            // Legacy local-light grid path disabled until Mega Lights replaces it.
            // Lighting::FillLightGrid(gfxContext, m_Camera, mainView);
            
            ScopedTimer _outerprof(L"Main Render", gfxContext);

            gfxContext.TransitionResource(g_SceneColorBuffer, D3D12_RESOURCE_STATE_RENDER_TARGET, true);
            gfxContext.ClearColor(g_SceneColorBuffer);

            TextureStreaming::BeginSceneFeedbackCapture(gfxContext);

            Renderer::RenderVisibility(gfxContext, mainView, frameConstants, /*deferFinalHzb=*/true);

            if (useVsm)
            {
                Renderer::VirtualShadowMap::MarkRequestedPages(gfxContext, mainView);
                Renderer::VirtualShadowMap::AllocateRequestedPages(gfxContext);
                Renderer::VirtualShadowMap::BuildPhysicalPageRenderData(gfxContext);
            }

            Renderer::ResolveVBufferToGBuffer(gfxContext, mainView, frameConstants);

            const bool drewStaticHlod = StaticHlodRenderer::RenderToGBuffer(gfxContext, mainView, frameConstants);

            Renderer::FinalizeSceneHZB(gfxContext, mainView, drewStaticHlod);

            if (useVsm)
            {
                Renderer::VirtualShadowMap::RenderDirectionalPhysicalPagesDepth(gfxContext, frameConstants);
            }
            else if (Renderer::IShadowBackend* shadowBackend = Renderer::GetShadowBackend())
            {
                if (auto* csmBackend = dynamic_cast<Renderer::CsmShadowBackend*>(shadowBackend))
                {
                    bool hasDynamic = (Renderer::GetViewMode() == 10u);
                    if (!hasDynamic)
                    {
                        hasDynamic = ModelInstanceManager::HasObjectMotion();
                        if (!hasDynamic)
                        {
                            if (const Model* srcModel = ModelInstanceManager::GetSourceModel())
                            {
                                hasDynamic = (srcModel->m_NumJoints > 0u);
                            }
                        }
                    }
                    csmBackend->SetHasDynamicCasters(hasDynamic);
                }
                Renderer::DirectionalSunParams sunParams;
                sunParams.Direction = SunDirection;
                sunParams.Color = ColorTemperatureToLinearRec709(g_SunColorTemperatureK);
                sunParams.Intensity = g_SunLightIntensity;
                sunParams.AngularDiameterDeg = g_SunAngularDiameter;
                shadowBackend->PrepareShadowViews(gfxContext, mainView, sunParams);
                shadowBackend->RenderShadows(gfxContext, frameConstants);
            }

            XeGTAO::Render(gfxContext, viewConstants.ProjMatrix);

            Lighting::RenderDeferredLighting(gfxContext, mainView, frameConstants);

            TextureStreaming::ResolveSceneFeedbackCapture(gfxContext);

            Renderer::DrawSkybox(gfxContext, mainView, frameConstants);

            Lighting::RenderSh9ProbeSpheres(gfxContext, mainView);
        }
    }

    const bool needsTemporalOrVelocity =
        TemporalEffects::EnableTAA ||
        TemporalEffects::UsesDlss() ||
        MotionBlur::Enable ||
        DepthOfField::Enable;

    if (needsTemporalOrVelocity)
    {
        SSAO::LinearizeZ(gfxContext.GetComputeContext(), m_Camera, FrameIndex);

        // Camera velocity covers the whole image; rigid object motion replaces its visible pixels.
        const Matrix4 reprojection = historyValid
            ? viewConstants.PrevViewProjMatrix * viewConstants.InverseViewProjMatrix : Matrix4(kIdentity);
        const Matrix4 skyReprojection = historyValid
            ? viewConstants.PrevProjMatrix * Matrix4(viewConstants.PrevViewMatrix.Get3x3()) *
                Matrix4(Transpose(viewConstants.ViewMatrix.Get3x3())) * Invert(viewConstants.ProjMatrix)
            : Matrix4(kIdentity);
        EngineProfiling::BeginBlock(L"Reconstruction Motion Vectors", &gfxContext);
        MotionBlur::GenerateCameraVelocityBuffer(gfxContext, reprojection,
            m_Camera.GetNearClip(), m_Camera.GetFarClip(), true, jitterDeltaX, jitterDeltaY, &skyReprojection);
        Renderer::GenerateObjectVelocity(gfxContext, mainView, m_Camera.GetFarClip());
        EngineProfiling::EndBlock(&gfxContext);
    }

    PostEffects::PrepareExposure(gfxContext);

    if (needsTemporalOrVelocity)
    {
        TemporalEffects::ResolveImage(gfxContext);

        // These legacy passes operate before reconstruction and are not yet adapted
        // for DLSS inputs. Leave user settings intact so native rendering restores them.
        if (!TemporalEffects::UsesDlss() && !Reconstruction::GetStatus().nativeDebugView)
        {
            ParticleEffectManager::Render(gfxContext, m_Camera, g_SceneColorBuffer, g_SceneDepthBuffer, g_LinearDepth[FrameIndex]);

            // Until I work out how to couple these two, it's "either-or".
            if (DepthOfField::Enable)
                DepthOfField::Render(gfxContext, m_Camera.GetNearClip(), m_Camera.GetFarClip());
            else
                MotionBlur::RenderObjectBlur(gfxContext, g_VelocityBuffer);
        }
    }

    const uint64_t sceneRenderFence = gfxContext.Finish();
    TextureStreaming::CommitSceneStreamingFrame(sceneRenderFence);
    Reconstruction::Render();
    Reconstruction::CaptureDiagnostics(m_Camera.GetNearClip(), m_Camera.GetFarClip());
    ModelInstanceManager::CommitRenderedTransforms();
    TemporalEffects::CommitFrame();
    m_PreviousView = viewConstants;
    m_PrevCamera = m_Camera;
    m_HasPreviousFrame = true;

    if (!m_AutoDumpGpuMemPath.empty())
    {
        if (m_AutoDumpGpuMemDelayFrames > 0)
        {
            --m_AutoDumpGpuMemDelayFrames;
        }
        else
        {
            ExecuteGpuMemoryDump(std::filesystem::path(m_AutoDumpGpuMemPath));
            m_AutoDumpGpuMemPath.clear();
        }
    }

    ++m_RenderedFrames;
    const auto nowBench = std::chrono::steady_clock::now();
    if (m_BenchMeasureFrames > 0u && m_RenderedFrames > m_BenchWarmupFrames && m_RenderedFrames <= m_SmokeFramesTarget)
    {
        const float wallMs = m_HasLastBenchFrameEnd
            ? static_cast<float>(std::chrono::duration<double, std::milli>(nowBench - m_LastBenchFrameEnd).count())
            : 0.0f;
        if (m_HasLastBenchFrameEnd)
            m_BenchWallMs.push_back(wallMs);
        m_BenchTotalGpuMs.push_back(EngineProfiling::GetLastTotalGpuTimeMs());
        m_BenchMainRenderMs.push_back(EngineProfiling::GetBlockGpuTimeMs(L"Main Render"));
        m_BenchRenderVisMs.push_back(EngineProfiling::GetBlockGpuTimeMs(L"Renderer::RenderVisibility"));
        m_BenchVisPass0Ms.push_back(EngineProfiling::GetBlockGpuTimeMs(L"Vis Pass 0"));
        m_BenchVisPass1Ms.push_back(EngineProfiling::GetBlockGpuTimeMs(L"Vis Pass 1"));
        m_BenchResolveMs.push_back(EngineProfiling::GetBlockGpuTimeMs(L"Renderer::ResolveVBufferToGBuffer"));
        const uint32_t sampleIdx = static_cast<uint32_t>(m_BenchTotalGpuMs.size());
        if (sampleIdx % 30u == 0u || sampleIdx == m_BenchMeasureFrames)
        {
            const auto vgTel = GeometryStreaming::GetStats();
            Utility::Printf(
                "[Bench-VG] f=%u res=%u/%u (soft=%u hard=%u) pend=%u q=%u evictable=%u evict=%u(tot=%u) lod=%.2f(tgt=%.2f soft=%.2f mem=%.2f)\n",
                sampleIdx,
                vgTel.ResidentSlots, vgTel.CapacitySlots,
                vgTel.SoftBudgetSlots, vgTel.HardBudgetSlots,
                vgTel.PendingIoPages, vgTel.QueuedPages,
                vgTel.EvictablePages, vgTel.EvictedLastFrame, vgTel.EvictedTotal,
                vgTel.AdaptiveLodScale, vgTel.TargetSoftLodScale, vgTel.ActualSoftLodScale, vgTel.PressureBiasScale);
        }
    }
    m_LastBenchFrameEnd = nowBench;
    m_HasLastBenchFrameEnd = true;

    if (m_SmokeFramesTarget > 0u && m_RenderedFrames == m_SmokeFramesTarget)
    {
        const auto elapsedMs = std::chrono::duration<double, std::milli>(
            nowBench - m_SmokeStartTime).count();
        const double avgMs = elapsedMs / static_cast<double>(m_RenderedFrames);
        const Graphics::DeviceCaps& caps = Graphics::GetDeviceCaps();
        const FrameResolution& smokeFrameRes = Display::GetFrameResolution();
        Utility::Printf(
            "[SceneViewer Smoke] tier=%s sm=0x%X mode=%s render=%ux%u output=%ux%u frames=%u avgMs=%.2f gpuAvgMs=%.2f\n",
            Graphics::FeatureTierToString(caps.Tier),
            static_cast<unsigned>(caps.HighestShaderModel),
            Renderer::LightingModeToString(m_LightingPolicy.GetEffectiveMode()),
            smokeFrameRes.renderSize.width,
            smokeFrameRes.renderSize.height,
            smokeFrameRes.outputSize.width,
            smokeFrameRes.outputSize.height,
            m_RenderedFrames,
            avgMs,
            EngineProfiling::GetTotalGpuTimeMs());

        if (m_BenchMeasureFrames > 0u)
        {
            float gpuMean = 0.0f, gpuP95 = 0.0f;
            float mainMean = 0.0f, mainP95 = 0.0f;
            float visMean = 0.0f, visP95 = 0.0f;
            float p0Mean = 0.0f, p0P95 = 0.0f;
            float p1Mean = 0.0f, p1P95 = 0.0f;
            float resMean = 0.0f, resP95 = 0.0f;
            float wallMean = 0.0f, wallP95 = 0.0f;
            ComputeMeanAndP95(m_BenchTotalGpuMs, gpuMean, gpuP95);
            ComputeMeanAndP95(m_BenchMainRenderMs, mainMean, mainP95);
            ComputeMeanAndP95(m_BenchRenderVisMs, visMean, visP95);
            ComputeMeanAndP95(m_BenchVisPass0Ms, p0Mean, p0P95);
            ComputeMeanAndP95(m_BenchVisPass1Ms, p1Mean, p1P95);
            ComputeMeanAndP95(m_BenchResolveMs, resMean, resP95);
            ComputeMeanAndP95(m_BenchWallMs, wallMean, wallP95);

            Utility::Printf(
                "[Bench] cam=%s nodeHzb=%d meshletHzb=%d debugStats=%d lodFirst=%d p1Mask=%d tiered=%d eye=(%.1f,%.1f,%.1f) warmup=%u samples=%zu\n",
                m_BenchCameraMode.c_str(),
                Renderer::BfsIndirectDagCuller::IsNodeHzbEnabled() ? 1 : 0,
                Renderer::BfsIndirectDagCuller::IsMeshletHzbEnabled() ? 1 : 0,
                Renderer::BfsIndirectDagCuller::IsDebugStatsEnabled() ? 1 : 0,
                Renderer::BfsIndirectDagCuller::IsLodBeforeHzbEnabled() ? 1 : 0,
                Renderer::BfsIndirectDagCuller::IsPass1MaskEnabled() ? 1 : 0,
                Renderer::BfsIndirectDagCuller::IsTieredCullEnabled() ? 1 : 0,
                static_cast<float>(m_BenchInitialEye.GetX()),
                static_cast<float>(m_BenchInitialEye.GetY()),
                static_cast<float>(m_BenchInitialEye.GetZ()),
                m_BenchWarmupFrames,
                m_BenchTotalGpuMs.size());
            Utility::Printf(
                "[Bench] TotalGPU=%.2f/%.2f | MainRender=%.2f/%.2f | RenderVis=%.2f/%.2f | P0=%.2f/%.2f | P1=%.2f/%.2f | Resolve=%.2f/%.2f | Wall=%.2f/%.2f ms (mean/p95)\n",
                gpuMean, gpuP95, mainMean, mainP95, visMean, visP95, p0Mean, p0P95, p1Mean, p1P95, resMean, resP95, wallMean, wallP95);

            const auto visStats = Renderer::GetLastVisCullStats();
            if (visStats.Valid)
            {
                const uint32_t totalOpq = visStats.Pass0OpaqueMeshlets + visStats.Pass1OpaqueMeshlets;
                const uint32_t totalSpec = visStats.Pass0AlphaMeshlets + visStats.Pass1AlphaMeshlets;
                Utility::Printf(
                    "[Bench] VisMeshlets: Opq=%u (P0=%u+P1=%u) | Spec=%u (P0=%u+P1=%u) | CandGrp=%u+%u | Nodes=%u+%u\n",
                    totalOpq, visStats.Pass0OpaqueMeshlets, visStats.Pass1OpaqueMeshlets,
                    totalSpec, visStats.Pass0AlphaMeshlets, visStats.Pass1AlphaMeshlets,
                    visStats.Pass0CandidateGroups, visStats.Pass1CandidateGroups,
                    visStats.Pass0NodesWritten, visStats.Pass1NodesWritten);
                Utility::Printf(
                    "[Bench] Overflows: Opq=%u Spec=%u Cand=%u Nodes=%u\n",
                    visStats.OverflowOpaque, visStats.OverflowSpecial,
                    visStats.OverflowCandidates, visStats.OverflowNodes);
                if (visStats.DebugStatsEnabled)
                {
                    Utility::Printf(
                        "[Bench] MeshletCats: 1S-Opq=%u | 2S-Opq=%u | Mirr=%u | AlphaT=%u\n",
                        visStats.OpaqueSingleSided, visStats.OpaqueTwoSided,
                        visStats.MirroredMeshlets, visStats.AlphaTestMeshlets);
                    Utility::Printf(
                        "[Bench] TriHist: <=16=%u | 17-32=%u | 33-64=%u | 65-84=%u\n",
                        visStats.TriHist[0], visStats.TriHist[1],
                        visStats.TriHist[2], visStats.TriHist[3]);
                }
            }
        }
        EngineProfiling::DumpStatsToStdout();
    }
}

bool SceneViewer::IsDone( void )
{
    if (m_SmokeFramesTarget > 0u && m_RenderedFrames >= m_SmokeFramesTarget)
        return true;
    return GameCore::IGameApp::IsDone();
}

void SceneViewer::RenderUI( GraphicsContext& context )
{
    Reconstruction::PresentDiagnostics(context, GetFrameColor());

    if (s_DisplayStreamingStats && !m_ShowLoadingUI)
    {
        const auto now = std::chrono::steady_clock::now();
        if (!m_HasGpuMemSnapshot || (now - m_LastGpuMemSnapshotTime) >= std::chrono::milliseconds(250))
        {
            if (!m_HasGpuMemSnapshot)
                Graphics::QueryVideoMemoryInfo(m_CachedVideoMemInfo);
            GpuMemory::GetMemorySnapshot(m_CachedGpuMemSnapshot);
            m_CachedVideoMemInfo.Budget = m_CachedGpuMemSnapshot.Budget.LocalBudgetBytes;
            m_CachedVideoMemInfo.CurrentUsage = m_CachedGpuMemSnapshot.Budget.LocalUsageBytes;
            m_CachedVideoMemPressure = Graphics::EvaluateVideoMemoryPressure(m_CachedVideoMemInfo);
            m_LastGpuMemSnapshotTime = now;
            m_HasGpuMemSnapshot = true;
        }
        const Graphics::VideoMemoryInfo& memInfo = m_CachedVideoMemInfo;
        const Graphics::VideoMemoryPressure pressure = m_CachedVideoMemPressure;
        const GpuMemory::MemorySnapshot& gpuMem = m_CachedGpuMemSnapshot;
        const auto vg = GeometryStreaming::GetStats();
        const auto vt = TextureStreaming::GetStats();

        const uint64_t usedMiB = memInfo.CurrentUsage >> 20;
        const uint64_t budgetMiB = memInfo.Budget >> 20;
        const uint32_t pct = (memInfo.Budget > 0u)
            ? static_cast<uint32_t>((static_cast<double>(memInfo.CurrentUsage) * 100.0) / static_cast<double>(memInfo.Budget) + 0.5)
            : 0u;

        const uint64_t dmaAllocMiB = gpuMem.Budget.LocalStats.AllocationBytes >> 20;
        const uint64_t dmaBlockMiB = gpuMem.Budget.LocalStats.BlockBytes >> 20;
        const double unusedPct = (gpuMem.Budget.LocalStats.BlockBytes > 0ull)
            ? (static_cast<double>(gpuMem.Budget.LocalStats.BlockBytes - gpuMem.Budget.LocalStats.AllocationBytes) * 100.0 /
               static_cast<double>(gpuMem.Budget.LocalStats.BlockBytes))
            : 0.0;
        const uint64_t extVramBytes = (gpuMem.Budget.LocalUsageBytes > gpuMem.Budget.LocalStats.BlockBytes)
            ? (gpuMem.Budget.LocalUsageBytes - gpuMem.Budget.LocalStats.BlockBytes)
            : 0ull;

        const char* pressureBadge = "[Ample]";
        ImVec4 pressureColor(0.35f, 0.90f, 0.45f, 1.0f);
        if (pressure == Graphics::VideoMemoryPressure::Tight)
        {
            pressureBadge = "[Tight]";
            pressureColor = ImVec4(0.95f, 0.80f, 0.25f, 1.0f);
        }
        else if (pressure == Graphics::VideoMemoryPressure::OverBudget)
        {
            pressureBadge = "[OverBudget]";
            pressureColor = ImVec4(0.95f, 0.30f, 0.30f, 1.0f);
        }

        const ImVec4 mutedColor(0.65f, 0.69f, 0.75f, 1.0f);
        const ImVec4 warnColor(0.95f, 0.80f, 0.25f, 1.0f);
        const ImVec4 highOccColor(0.95f, 0.55f, 0.25f, 1.0f);
        const ImVec4 alertColor(0.95f, 0.35f, 0.30f, 1.0f);
        const ImVec4 activeIoColor(0.45f, 0.85f, 1.00f, 1.0f);

        struct VramSegment
        {
            const char* Label;
            uint64_t Bytes;
            ImU32 Color;
        };
        constexpr size_t kSegmentCount = 6;
        const VramSegment segments[kSegmentCount] =
        {
            { "VT",        gpuMem.VtPhysicalTilePool.BlockBytes, IM_COL32( 78, 154, 241, 235) },
            { "VT Tail",   gpuMem.VtResidentTails.BlockBytes,    IM_COL32( 62, 198, 212, 235) },
            { "VG",        gpuMem.VgGeometryChunks.BlockBytes,   IM_COL32( 86, 196, 120, 235) },
            { "RT",        gpuMem.RenderTargets.BlockBytes,      IM_COL32(168, 122, 232, 235) },
            { "General",   gpuMem.StaticDefault.BlockBytes,      IM_COL32(150, 160, 174, 225) },
            { "Untracked", extVramBytes,                         IM_COL32(235, 148,  68, 235) },
        };
        uint64_t segmentTotalBytes = 0ull;
        for (const VramSegment& seg : segments)
            segmentTotalBytes += seg.Bytes;

        const float lineHeight = ImGui::GetTextLineHeight();
        const float swatchSize = std::max(7.0f, std::round(lineHeight * 0.55f));
        const float dotRadius = std::max(3.0f, std::round(lineHeight * 0.24f));
        const float colSystemWidth = std::max(
            ImGui::CalcTextSize("System").x,
            dotRadius * 2.0f + 5.0f + ImGui::CalcTextSize("VG").x) + 4.0f;
        const float colMemWidth = std::max(ImGui::CalcTextSize("Mem").x, ImGui::CalcTextSize("99999 MiB").x);
        const float colIoWidth = std::max(ImGui::CalcTextSize("IO").x, ImGui::CalcTextSize("9999").x) + 8.0f;
        const float colAdaptiveWidth = std::max(ImGui::CalcTextSize("Adaptive").x, ImGui::CalcTextSize("Mip +4.00 (MAX)").x) + 4.0f;
        const float colPoolUsageMinWidth = std::max(ImGui::CalcTextSize("Pool Usage").x, ImGui::CalcTextSize("99999 / 99999 (100%)").x);
        constexpr float kCellPadX = 6.0f;

        const float legendEstimateWidth =
            ImGui::CalcTextSize("VT99999VTTail999VG9999RT9999General9999Untracked9999").x +
            ImGui::CalcTextSize(" ").x +
            static_cast<float>(kSegmentCount) * (swatchSize + 4.0f + 6.0f) +
            static_cast<float>(kSegmentCount - 1) * 12.0f;
        const float tableEstimateWidth =
            colSystemWidth + colPoolUsageMinWidth + colMemWidth + colIoWidth + colAdaptiveWidth +
            4.0f * (kCellPadX * 2.0f);
        const float minHudWidth = std::max(legendEstimateWidth, tableEstimateWidth) + ImGui::GetStyle().WindowPadding.x * 2.0f;

        const float frameRateBottom = 10.0f + lineHeight + ImGui::GetStyle().WindowPadding.y * 2.0f + 6.0f;
        ImGui::SetNextWindowPos(ImVec2(10.0f, frameRateBottom), ImGuiCond_FirstUseEver);
        ImGui::SetNextWindowSizeConstraints(ImVec2(minHudWidth, 0.0f), ImVec2(FLT_MAX, FLT_MAX));
        ImGui::SetNextWindowBgAlpha(0.45f);
        const ImGuiWindowFlags hudFlags = ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_AlwaysAutoResize |
            ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_NoNav;
        if (ImGui::Begin("Streaming Stats", nullptr, hudFlags))
        {
            // Row 1: Overall VRAM usage and pressure badge
            ImGui::TextColored(mutedColor, "VRAM");
            ImGui::SameLine(0.0f, 8.0f);
            ImGui::Text("%llu / %llu MiB (%u%%)", usedMiB, budgetMiB, pct);
            const float badgeWidth = ImGui::CalcTextSize(pressureBadge).x;
            ImGui::SameLine();
            const float availAfterHeader = ImGui::GetContentRegionAvail().x;
            if (availAfterHeader > badgeWidth)
                ImGui::SetCursorPosX(ImGui::GetCursorPosX() + (availAfterHeader - badgeWidth));
            ImGui::TextColored(pressureColor, "%s", pressureBadge);

            // Row 2: Stacked VRAM breakdown bar
            const float barWidth = std::max(ImGui::GetContentRegionAvail().x, 120.0f);
            const float barHeight = std::max(8.0f, std::round(lineHeight * 0.65f));
            const ImVec2 barMin = ImGui::GetCursorScreenPos();
            const ImVec2 barMax(barMin.x + barWidth, barMin.y + barHeight);
            ImDrawList* hudDrawList = ImGui::GetWindowDrawList();
            hudDrawList->AddRectFilled(barMin, barMax, IM_COL32(255, 255, 255, 26), 2.0f);

            const uint64_t barScaleBytes = std::max(memInfo.Budget, segmentTotalBytes);
            if (barScaleBytes > 0ull)
            {
                float cursorX = barMin.x;
                for (const VramSegment& seg : segments)
                {
                    if (seg.Bytes == 0ull)
                        continue;
                    const float segWidth = static_cast<float>(
                        (static_cast<double>(seg.Bytes) / static_cast<double>(barScaleBytes)) * static_cast<double>(barWidth));
                    const float nextX = std::min(barMax.x, cursorX + segWidth);
                    if (nextX > cursorX + 0.5f)
                    {
                        hudDrawList->AddRectFilled(ImVec2(cursorX, barMin.y), ImVec2(nextX, barMax.y), seg.Color);
                        cursorX = nextX;
                    }
                }
                if (memInfo.Budget > 0ull && segmentTotalBytes > memInfo.Budget)
                {
                    const float budgetX = barMin.x + static_cast<float>(
                        (static_cast<double>(memInfo.Budget) / static_cast<double>(barScaleBytes)) * static_cast<double>(barWidth));
                    hudDrawList->AddLine(
                        ImVec2(budgetX, barMin.y - 1.0f),
                        ImVec2(budgetX, barMax.y + 1.0f),
                        IM_COL32(255, 255, 255, 230), 2.0f);
                }
            }
            hudDrawList->AddRect(barMin, barMax, IM_COL32(255, 255, 255, 48), 2.0f);
            ImGui::Dummy(ImVec2(barWidth, barHeight));
            if (ImGui::BeginItemTooltip())
            {
                if (memInfo.DedicatedVideoMemory > 0ull)
                    ImGui::Text("Dedicated GPU VRAM: %llu MiB (OS Budget: %llu MiB)", memInfo.DedicatedVideoMemory >> 20, budgetMiB);
                ImGui::Text("D3D12MA Local: %llu / %llu MiB (unused %.1f%%, %u blks, %u allocs)",
                    dmaAllocMiB, dmaBlockMiB, unusedPct,
                    gpuMem.Budget.LocalStats.BlockCount, gpuMem.Budget.LocalStats.AllocationCount);
                ImGui::Text("RT: %llu/%llu | VT Tail: %llu/%llu | General: %llu/%llu MiB",
                    gpuMem.RenderTargets.AllocationBytes >> 20, gpuMem.RenderTargets.BlockBytes >> 20,
                    gpuMem.VtResidentTails.AllocationBytes >> 20, gpuMem.VtResidentTails.BlockBytes >> 20,
                    gpuMem.StaticDefault.AllocationBytes >> 20, gpuMem.StaticDefault.BlockBytes >> 20);
                ImGui::Text("Staging (SysRAM): %llu / %llu MiB | Freeing: %u VT tiles, %u VG chunks",
                    gpuMem.Staging.AllocationBytes >> 20, gpuMem.Staging.BlockBytes >> 20,
                    vt.FreeingTiles, vg.FreeingChunks);
                ImGui::EndTooltip();
            }

            // Row 3: Compact color-matched legend (fixed order)
            for (size_t i = 0; i < kSegmentCount; ++i)
            {
                if (i > 0)
                    ImGui::SameLine(0.0f, 12.0f);
                const VramSegment& seg = segments[i];
                const uint64_t segMiB = seg.Bytes >> 20;
                const ImVec2 swatchPos = ImGui::GetCursorScreenPos();
                const float swatchY = swatchPos.y + (lineHeight - swatchSize) * 0.5f;
                hudDrawList->AddRectFilled(
                    ImVec2(swatchPos.x, swatchY),
                    ImVec2(swatchPos.x + swatchSize, swatchY + swatchSize),
                    seg.Color, 1.5f);
                ImGui::Dummy(ImVec2(swatchSize, lineHeight));
                ImGui::SameLine(0.0f, 4.0f);
                ImGui::TextColored(mutedColor, "%s", seg.Label);
                ImGui::SameLine(0.0f, 6.0f);
                if (segMiB == 0ull)
                    ImGui::TextColored(mutedColor, "0");
                else
                    ImGui::Text("%llu", segMiB);
            }

            ImGui::Spacing();
            ImGui::Separator();
            ImGui::Spacing();

            // Rows 4-6: Streaming systems table
            ImGui::PushStyleVar(ImGuiStyleVar_CellPadding, ImVec2(kCellPadX, 2.0f));
            const ImGuiTableFlags tableFlags =
                ImGuiTableFlags_SizingFixedFit |
                ImGuiTableFlags_NoBordersInBody |
                ImGuiTableFlags_NoPadOuterX;
            if (ImGui::BeginTable("##StreamingSystems", 5, tableFlags, ImVec2(barWidth, 0.0f)))
            {
                ImGui::TableSetupColumn("System",     ImGuiTableColumnFlags_WidthFixed, colSystemWidth);
                ImGui::TableSetupColumn("Pool Usage", ImGuiTableColumnFlags_WidthStretch);
                ImGui::TableSetupColumn("Mem",        ImGuiTableColumnFlags_WidthFixed, colMemWidth);
                ImGui::TableSetupColumn("IO",         ImGuiTableColumnFlags_WidthFixed, colIoWidth);
                ImGui::TableSetupColumn("Adaptive",   ImGuiTableColumnFlags_WidthFixed, colAdaptiveWidth);

                const ImVec4 textColor = ImGui::GetStyleColorVec4(ImGuiCol_Text);
                auto drawRightAligned = [](const ImVec4& color, const char* text)
                {
                    const float textWidth = ImGui::CalcTextSize(text).x;
                    const float avail = ImGui::GetContentRegionAvail().x;
                    if (avail > textWidth)
                        ImGui::SetCursorPosX(ImGui::GetCursorPosX() + (avail - textWidth));
                    ImGui::TextColored(color, "%s", text);
                };

                ImGui::TableNextRow();
                ImGui::TableSetColumnIndex(0);
                ImGui::TextColored(mutedColor, "System");
                ImGui::TableSetColumnIndex(1);
                ImGui::TextColored(mutedColor, "Pool Usage");
                ImGui::TableSetColumnIndex(2);
                drawRightAligned(mutedColor, "Mem");
                ImGui::TableSetColumnIndex(3);
                drawRightAligned(mutedColor, "IO");
                ImGui::TableSetColumnIndex(4);
                drawRightAligned(mutedColor, "Adaptive");

                auto drawSystemDot = [&](ImU32 color, const char* name)
                {
                    const ImVec2 dotPos = ImGui::GetCursorScreenPos();
                    hudDrawList->AddCircleFilled(
                        ImVec2(dotPos.x + dotRadius, dotPos.y + lineHeight * 0.5f),
                        dotRadius, color);
                    ImGui::Dummy(ImVec2(dotRadius * 2.0f, lineHeight));
                    ImGui::SameLine(0.0f, 5.0f);
                    ImGui::TextUnformatted(name);
                };

                auto occupancyColor = [&](uint32_t occPct) -> const ImVec4&
                {
                    if (occPct >= 98u)
                        return highOccColor;
                    if (occPct >= 90u)
                        return warnColor;
                    return textColor;
                };

                char cellBuf[64];

                // VT Row
                ImGui::TableNextRow();
                ImGui::TableSetColumnIndex(0);
                drawSystemDot(segments[0].Color, "VT");
                if (vt.Initialized)
                {
                    const uint32_t vtOccPct = (vt.CapacityTiles > 0u)
                        ? static_cast<uint32_t>((static_cast<double>(vt.ResidentTiles) * 100.0) / static_cast<double>(vt.CapacityTiles) + 0.5)
                        : 0u;
                    ImGui::TableSetColumnIndex(1);
                    ImGui::TextColored(occupancyColor(vtOccPct), "%u / %u (%u%%)", vt.ResidentTiles, vt.CapacityTiles, vtOccPct);

                    ImGui::TableSetColumnIndex(2);
                    snprintf(cellBuf, sizeof(cellBuf), "%llu MiB", vt.PoolBytes >> 20);
                    drawRightAligned(textColor, cellBuf);

                    ImGui::TableSetColumnIndex(3);
                    snprintf(cellBuf, sizeof(cellBuf), "%u", vt.PendingIoTiles);
                    drawRightAligned(vt.PendingIoTiles > 0u ? activeIoColor : mutedColor, cellBuf);

                    ImGui::TableSetColumnIndex(4);
                    if (vt.AdaptiveMipBias >= 3.99f)
                    {
                        snprintf(cellBuf, sizeof(cellBuf), "Mip +%.2f (MAX)", vt.AdaptiveMipBias);
                        drawRightAligned(alertColor, cellBuf);
                    }
                    else if (vt.AdaptiveMipBias > 0.005f)
                    {
                        snprintf(cellBuf, sizeof(cellBuf), "Mip +%.2f", vt.AdaptiveMipBias);
                        drawRightAligned(warnColor, cellBuf);
                    }
                    else
                    {
                        drawRightAligned(mutedColor, "Mip +0.00");
                    }
                }
                else
                {
                    ImGui::TableSetColumnIndex(1);
                    ImGui::TextColored(mutedColor, "inactive");
                }

                // VG Row
                ImGui::TableNextRow();
                ImGui::TableSetColumnIndex(0);
                drawSystemDot(segments[2].Color, "VG");
                const uint32_t vgOccPct = (vg.CapacitySlots > 0u)
                    ? static_cast<uint32_t>((static_cast<double>(vg.ResidentSlots) * 100.0) / static_cast<double>(vg.CapacitySlots) + 0.5)
                    : 0u;
                ImGui::TableSetColumnIndex(1);
                ImGui::TextColored(occupancyColor(vgOccPct), "%u / %u (%u%%)", vg.ResidentSlots, vg.CapacitySlots, vgOccPct);

                ImGui::TableSetColumnIndex(2);
                snprintf(cellBuf, sizeof(cellBuf), "%llu MiB", vg.AllocatedBytes >> 20);
                drawRightAligned(textColor, cellBuf);

                ImGui::TableSetColumnIndex(3);
                snprintf(cellBuf, sizeof(cellBuf), "%u", vg.PendingIoPages);
                drawRightAligned(vg.PendingIoPages > 0u ? activeIoColor : mutedColor, cellBuf);

                ImGui::TableSetColumnIndex(4);
                if (vg.AdaptiveLodScale >= 63.9f)
                {
                    snprintf(cellBuf, sizeof(cellBuf), "LOD %.1fx (MAX)", vg.AdaptiveLodScale);
                    drawRightAligned(alertColor, cellBuf);
                }
                else if (vg.AdaptiveLodScale > 1.005f)
                {
                    snprintf(cellBuf, sizeof(cellBuf), "LOD %.2fx", vg.AdaptiveLodScale);
                    drawRightAligned(warnColor, cellBuf);
                }
                else
                {
                    drawRightAligned(mutedColor, "LOD 1.00x");
                }

                ImGui::EndTable();
            }
            ImGui::PopStyleVar();
            ImGui::TextColored(
                mutedColor,
                "VG-Telem: soft/hard=%u/%u q=%u pend=%u evictable=%u evict=%u(tot=%u) lod=%.2f(tgt=%.2f,mem=%.2f)",
                vg.SoftBudgetSlots, vg.HardBudgetSlots,
                vg.QueuedPages, vg.PendingIoPages,
                vg.EvictablePages, vg.EvictedLastFrame, vg.EvictedTotal,
                vg.AdaptiveLodScale, vg.TargetSoftLodScale, vg.PressureBiasScale);

            const FrameResolution& res = Display::GetFrameResolution();
            const uint32_t probeCount = (m_ProbeVolumeSystem.IsLoaded() && m_ProbeVolumeSystem.GetIrradianceGrid())
                ? m_ProbeVolumeSystem.GetIrradianceGrid()->GetProbeCount()
                : 0u;
            const uint32_t activeViewMode = Renderer::GetViewMode();
            const char* activeViewLabel = Renderer::GetViewModeLabel(activeViewMode);
            const auto hlodStats = HlodRuntimeManager::GetStats();
            const auto staticHlodStats = StaticHlodRenderer::GetStats();
            ImGui::Separator();
            if (staticHlodStats.Loaded && hlodStats.TotalClusters > 0u)
            {
                ImGui::TextColored(
                    (activeViewMode != 0u) ? warnColor : mutedColor,
                    "GI: %s | View: %s (%u) | VLM: %s | SH9: %u | SHLOD: %u/%u/%u (%uk tris) | %ux%u -> %ux%u",
                    Renderer::LightingModeToString(m_LightingPolicy.GetEffectiveMode()),
                    activeViewLabel,
                    activeViewMode,
                    m_VirtualLightmapSystem.IsLoaded() ? "ready" : "none",
                    probeCount,
                    staticHlodStats.DrawnClusters,
                    staticHlodStats.ActiveClusters,
                    hlodStats.TotalClusters,
                    staticHlodStats.DrawnTriangles / 1000u,
                    res.renderSize.width, res.renderSize.height,
                    res.outputSize.width, res.outputSize.height);
            }
            else if (hlodStats.Loaded && hlodStats.TotalClusters > 0u)
            {
                ImGui::TextColored(
                    (activeViewMode != 0u) ? warnColor : mutedColor,
                    "GI: %s | View: %s (%u) | VLM: %s | SH9: %u | HLOD: %u/%u | %ux%u -> %ux%u",
                    Renderer::LightingModeToString(m_LightingPolicy.GetEffectiveMode()),
                    activeViewLabel,
                    activeViewMode,
                    m_VirtualLightmapSystem.IsLoaded() ? "ready" : "none",
                    probeCount,
                    hlodStats.ActiveHlodClusters,
                    hlodStats.TotalClusters,
                    res.renderSize.width, res.renderSize.height,
                    res.outputSize.width, res.outputSize.height);
            }
            else
            {
                ImGui::TextColored(
                    (activeViewMode != 0u) ? warnColor : mutedColor,
                    "GI: %s | View: %s (%u) | VLM: %s | SH9: %u | %ux%u -> %ux%u",
                    Renderer::LightingModeToString(m_LightingPolicy.GetEffectiveMode()),
                    activeViewLabel,
                    activeViewMode,
                    m_VirtualLightmapSystem.IsLoaded() ? "ready" : "none",
                    probeCount,
                    res.renderSize.width, res.renderSize.height,
                    res.outputSize.width, res.outputSize.height);
            }
            const auto visStats = Renderer::GetLastVisCullStats();
            if (visStats.Valid)
            {
                const uint32_t totalOpq = visStats.Pass0OpaqueMeshlets + visStats.Pass1OpaqueMeshlets;
                const uint32_t totalSpec = visStats.Pass0AlphaMeshlets + visStats.Pass1AlphaMeshlets;
                ImGui::TextColored(mutedColor,
                    "VisMeshlets: Opq %.1fk (P0 %.1fk+P1 %.1fk) | Spec %.1fk (P0 %.1fk+P1 %.1fk) | CandGrp %u+%u",
                    totalOpq / 1000.0f, visStats.Pass0OpaqueMeshlets / 1000.0f, visStats.Pass1OpaqueMeshlets / 1000.0f,
                    totalSpec / 1000.0f, visStats.Pass0AlphaMeshlets / 1000.0f, visStats.Pass1AlphaMeshlets / 1000.0f,
                    visStats.Pass0CandidateGroups, visStats.Pass1CandidateGroups);
                if (visStats.DebugStatsEnabled)
                {
                    ImGui::TextColored(mutedColor,
                        "MeshletCats: 1S-Opq %.1fk | 2S-Opq %.1fk | Mirr %.1fk | AlphaT %.1fk",
                        visStats.OpaqueSingleSided / 1000.0f,
                        visStats.OpaqueTwoSided / 1000.0f,
                        visStats.MirroredMeshlets / 1000.0f,
                        visStats.AlphaTestMeshlets / 1000.0f);
                    ImGui::TextColored(mutedColor,
                        "TriHist: <=16:%.1fk | 17-32:%.1fk | 33-64:%.1fk | 65-84:%.1fk",
                        visStats.TriHist[0] / 1000.0f,
                        visStats.TriHist[1] / 1000.0f,
                        visStats.TriHist[2] / 1000.0f,
                        visStats.TriHist[3] / 1000.0f);
                }
                else
                {
                    ImGui::TextColored(mutedColor, "DebugStats: off (Renderer/BFS/Enable Debug Stats)");
                }
                if (visStats.OverflowOpaque > 0u || visStats.OverflowSpecial > 0u ||
                    visStats.OverflowCandidates > 0u || visStats.OverflowNodes > 0u)
                {
                    ImGui::TextColored(alertColor,
                        "OVERFLOW! Opq:%u Spec:%u Cand:%u Nodes:%u",
                        visStats.OverflowOpaque, visStats.OverflowSpecial,
                        visStats.OverflowCandidates, visStats.OverflowNodes);
                }
            }
            ImGui::TextColored(mutedColor, "Keys: [/] View | 0 Lit | F5 GI | F6 Probes | F7 Prof | F8 Res | Backspace Menu");
            if (!m_LightingPolicy.FallbackReason.empty())
                ImGui::TextColored(warnColor, "Fallback: %s", m_LightingPolicy.FallbackReason.c_str());
        }
        ImGui::End();
    }

    if (!m_ShowLoadingUI)
        return;

    ImGuiIO& io = ImGui::GetIO();
    const char* text = "Loading model...";
    const ImVec2 textSize = ImGui::CalcTextSize(text);
    const ImVec2 padding(24.0f, 16.0f);
    const ImVec2 windowSize(textSize.x + padding.x * 2.0f, textSize.y + padding.y * 2.0f);
    const ImVec2 windowPos((io.DisplaySize.x - windowSize.x) * 0.5f, (io.DisplaySize.y - windowSize.y) * 0.5f);

    ImDrawList* drawList = ImGui::GetBackgroundDrawList();
    drawList->AddRectFilled(ImVec2(0.0f, 0.0f), io.DisplaySize, IM_COL32(0, 0, 0, 120));

    ImGui::SetNextWindowPos(windowPos, ImGuiCond_Always);
    ImGui::SetNextWindowSize(windowSize, ImGuiCond_Always);
    const ImGuiWindowFlags flags = ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize |
        ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoNav |
        ImGuiWindowFlags_NoInputs | ImGuiWindowFlags_NoFocusOnAppearing;
    if (ImGui::Begin("Loading##SceneViewer", nullptr, flags))
    {
        ImGui::SetCursorPos(ImVec2(padding.x, padding.y));
        ImGui::TextUnformatted(text);
    }
    ImGui::End();
}
