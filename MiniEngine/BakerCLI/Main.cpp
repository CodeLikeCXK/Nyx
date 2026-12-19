#include "glTFLoader.h"
#include "ModelLoader.h"
#include "SceneManifest.h"
#include "LightingPolicy.h"
#include "TextureConvert.h"
#include "GraphicsCore.h"
#include "DeviceCaps.h"
#include "Utility.h"
#include "ProxyBvhBuilder.h"
#include "ComputeBvhRayTracer.h"
#include "VirtualLightmapBaker.h"
#include "PathTracedProbeBaker.h"
#include "VirtualLightmapSystem.h"
#include "ProbeVolumeSystem.h"
#include "CommandContext.h"
#include "ProgramDesc.h"
#include "ProgramUtils.h"
#include "RuntimeSlangBackend.h"
#include "Renderer.h"
#include "SamplerManager.h"
#include "GraphicsCommon.h"

#include <cmath>
#include <cstdio>
#include <cwchar>
#include <filesystem>
#include <objbase.h>
#include <string>
#include <vector>

extern "C" {
    __declspec(dllexport) extern const UINT D3D12SDKVersion = 621;
    __declspec(dllexport) extern const char* D3D12SDKPath = ".\\D3D12\\";
}

namespace
{
    struct BakerCliOptions
    {
        std::wstring Command;
        std::wstring InputPath;
        std::wstring OutputPath;
        std::wstring MiniPath;
        bool UseWarp = false;
        bool ProbeOnly = false;
        bool ForceRebuild = false;
        bool ForceGltf = false;
        bool VerifyRuntime = false;
        bool BcQualityExplicit = false;
        uint32_t AtlasResolution = 512u;
        uint32_t SamplesPerTexel = 8u;
        uint32_t BounceCount = 2u;
        uint32_t ProbeGridDim = 8u;
        uint32_t MaxProxyTris = 400000u;
        float SunAzimuthDeg = 30.0f;
        float SunElevationDeg = 55.0f;
        float SunAngularDiameterDeg = 0.533f;
        TextureBcEncoderMode EncoderMode = TextureBcEncoderMode::Auto;
        TextureBcQuality BcQuality = TextureBcQuality::Fast;
        uint32_t GpuChunkDim = 512u;
        uint32_t MaxTexDim = 0u;
    };

    void ComputeSunDirection(float azimuthDeg, float elevationDeg, float outDir[3])
    {
        constexpr float kDegToRad = 3.14159265359f / 180.0f;
        const float az = azimuthDeg * kDegToRad;
        const float el = elevationDeg * kDegToRad;
        const float cosEl = std::cos(el);
        // Light propagation direction pointing from sun toward scene origin.
        outDir[0] = -cosEl * std::cos(az);
        outDir[1] = -std::sin(el);
        outDir[2] = -cosEl * std::sin(az);
    }

    void PrintUsage()
    {
        std::wprintf(
            L"NyxBakerCLI - Headless asset cook & lighting baker for Nyx\n"
            L"Usage:\n"
            L"  NyxBakerCLI <command> [options]\n\n"
            L"Commands:\n"
            L"  cook-mesh       --input <scene.gltf> [--output <scene.mini>] [--force]\n"
            L"  cook-vt         --input <scene.gltf> [--output <scene.nyxvt>] [--force]\n"
            L"                  [--encoder <auto|gpu|cpu>] [--bc-quality <fast|default|high>] [--gpu-chunk <N>] [--max-tex-dim <N>]\n"
            L"  cook-shaders    [--output <Shaders_sm62.nyxshdr>] [--warp]\n"
            L"  bake-lighting   [--input <scene.gltf>] [--mini <scene.mini>] [--force-gltf] [--probe-only] [--warp] [--verify-runtime]\n"
            L"                  [--atlas-res <N>] [--spp <N>] [--bounces <N>] [--max-proxy-tris <N>]\n"
            L"                  [--encoder <auto|gpu|cpu>] [--gpu-chunk <N>] [--bc-quality <fast|default|high>]\n"
            L"                  [--sun-azimuth <deg>] [--sun-elevation <deg>] [--sun-diameter <deg>]\n"
            L"  bake-probes     [--input <scene.gltf>] [--mini <scene.mini>] [--force-gltf] [--probe-only] [--warp] [--verify-runtime]\n"
            L"                  [--probe-grid <N>] [--spp <N>] [--max-proxy-tris <N>]\n\n"
            L"Options:\n"
            L"  --help, -h         Show this help message\n"
            L"  --mini <path>      Explicit .mini cache for proxy extraction (auto-detected beside --input)\n"
            L"  --force-gltf       Bypass sibling .mini and extract proxy directly from glTF\n"
            L"  --warp             Force WARP software D3D12 adapter for headless GPU checks\n"
            L"  --probe-only       Probe D3D12 DeviceCaps & FeatureTier without writing baked archives\n"
            L"  --verify-runtime   Load back baked archives & test LightingPolicy mode resolution\n"
            L"  --encoder <mode>   BC6H/BC7 encoder selection: auto (default), gpu, cpu\n"
            L"  --bc-quality <q>   BC7 quality tier: fast, default (VLM default), high\n"
            L"  --gpu-chunk <N>    Max GPU compression tile edge in pixels (128..1024, default 512)\n"
            L"  --max-tex-dim <N>  Cap texture max dimension by skipping leading mips (0 = full res)\n"
            L"  --force            Rebuild output even if up to date\n");
    }

    bool ParseOptions(int argc, wchar_t** argv, BakerCliOptions& outOpts)
    {
        if (argc < 2)
            return false;

        for (int i = 1; i < argc; ++i)
        {
            const std::wstring arg = argv[i];
            if (arg == L"--help" || arg == L"-h" || arg == L"help")
                return false;

            if (outOpts.Command.empty() && !arg.empty() && arg[0] != L'-')
            {
                outOpts.Command = Utility::ToLower(arg);
                continue;
            }

            if ((arg == L"--input" || arg == L"-i") && i + 1 < argc)
                outOpts.InputPath = argv[++i];
            else if ((arg == L"--output" || arg == L"-o") && i + 1 < argc)
                outOpts.OutputPath = argv[++i];
            else if (arg == L"--mini" && i + 1 < argc)
                outOpts.MiniPath = argv[++i];
            else if (arg == L"--force-gltf")
                outOpts.ForceGltf = true;
            else if (arg == L"--warp")
                outOpts.UseWarp = true;
            else if (arg == L"--probe-only")
                outOpts.ProbeOnly = true;
            else if (arg == L"--verify-runtime")
                outOpts.VerifyRuntime = true;
            else if (arg == L"--force")
                outOpts.ForceRebuild = true;
            else if (arg == L"--atlas-res" && i + 1 < argc)
                outOpts.AtlasResolution = static_cast<uint32_t>(std::wcstoul(argv[++i], nullptr, 10));
            else if (arg == L"--spp" && i + 1 < argc)
                outOpts.SamplesPerTexel = static_cast<uint32_t>(std::wcstoul(argv[++i], nullptr, 10));
            else if (arg == L"--bounces" && i + 1 < argc)
                outOpts.BounceCount = static_cast<uint32_t>(std::wcstoul(argv[++i], nullptr, 10));
            else if (arg == L"--probe-grid" && i + 1 < argc)
                outOpts.ProbeGridDim = static_cast<uint32_t>(std::wcstoul(argv[++i], nullptr, 10));
            else if (arg == L"--max-proxy-tris" && i + 1 < argc)
                outOpts.MaxProxyTris = static_cast<uint32_t>(std::wcstoul(argv[++i], nullptr, 10));
            else if (arg == L"--sun-azimuth" && i + 1 < argc)
                outOpts.SunAzimuthDeg = std::wcstof(argv[++i], nullptr);
            else if (arg == L"--sun-elevation" && i + 1 < argc)
                outOpts.SunElevationDeg = std::wcstof(argv[++i], nullptr);
            else if (arg == L"--sun-diameter" && i + 1 < argc)
                outOpts.SunAngularDiameterDeg = std::wcstof(argv[++i], nullptr);
            else if (arg == L"--encoder" && i + 1 < argc)
            {
                const std::wstring val = Utility::ToLower(argv[++i]);
                if (val == L"gpu")
                    outOpts.EncoderMode = TextureBcEncoderMode::GpuOnly;
                else if (val == L"cpu")
                    outOpts.EncoderMode = TextureBcEncoderMode::CpuOnly;
                else
                    outOpts.EncoderMode = TextureBcEncoderMode::Auto;
            }
            else if (arg == L"--bc-quality" && i + 1 < argc)
            {
                const std::wstring val = Utility::ToLower(argv[++i]);
                if (val == L"default")
                    outOpts.BcQuality = TextureBcQuality::Default;
                else if (val == L"high")
                    outOpts.BcQuality = TextureBcQuality::High;
                else
                    outOpts.BcQuality = TextureBcQuality::Fast;
                outOpts.BcQualityExplicit = true;
            }
            else if (arg == L"--gpu-chunk" && i + 1 < argc)
            {
                outOpts.GpuChunkDim = static_cast<uint32_t>(std::wcstoul(argv[++i], nullptr, 10));
            }
            else if (arg == L"--max-tex-dim" && i + 1 < argc)
            {
                outOpts.MaxTexDim = static_cast<uint32_t>(std::wcstoul(argv[++i], nullptr, 10));
            }
        }

        return !outOpts.Command.empty();
    }

    std::wstring ResolveMiniPath(const BakerCliOptions& opts)
    {
        if (!opts.MiniPath.empty())
            return opts.MiniPath;
        if (opts.InputPath.empty())
            return L"";
        if (Utility::ToLower(Utility::GetFileExtension(opts.InputPath)) == L"mini")
            return opts.InputPath;
        if (!opts.ForceGltf)
        {
            const std::wstring sibling = Utility::RemoveExtension(opts.InputPath) + L".mini";
            std::error_code ec;
            if (std::filesystem::exists(sibling, ec) && !ec)
                return sibling;
        }
        return L"";
    }

    void PrintDeviceCapsSummary(const Graphics::DeviceCaps& caps)
    {
        const unsigned smMajor = (static_cast<unsigned>(caps.HighestShaderModel) >> 4) & 0xFu;
        const unsigned smMinor = static_cast<unsigned>(caps.HighestShaderModel) & 0xFu;
        std::wprintf(
            L"Headless D3D12 DeviceCaps:\n"
            L"  Adapter            : %ls\n"
            L"  FeatureTier        : %hs\n"
            L"  HighestShaderModel : SM %u.%u\n"
            L"  Architecture       : %hs%hs\n"
            L"  DedicatedVRAM      : %.1f MiB (LocalBudget %.1f MiB)\n"
            L"  ResourceBindingTier: %u\n"
            L"  Capabilities       : MeshShader=%d Int64Atomic=%d Int64Ops=%d TiledRes=%u SamplerFeedback=%u Raytracing=%u\n",
            caps.AdapterDescription.c_str(),
            Graphics::FeatureTierToString(caps.Tier),
            smMajor,
            smMinor,
            caps.IsUMA ? "UMA" : "Discrete",
            caps.IsTileBasedRenderer ? " (TBDR)" : "",
            static_cast<double>(caps.DedicatedVideoMemoryBytes) / (1024.0 * 1024.0),
            static_cast<double>(caps.LocalBudgetBytes) / (1024.0 * 1024.0),
            static_cast<unsigned>(caps.ResourceBindingTier),
            caps.MeshShaderSupported ? 1 : 0,
            caps.Int64AtomicSupported ? 1 : 0,
            caps.Int64ShaderOpsSupported ? 1 : 0,
            static_cast<unsigned>(caps.TiledResourcesTier),
            static_cast<unsigned>(caps.SamplerFeedbackTier),
            static_cast<unsigned>(caps.RaytracingTier));
    }
}

class NyxBakerCLI
{
public:
    int Run(const BakerCliOptions& opts)
    {
        if (opts.Command == L"cook-mesh")
            return RunCookMesh(opts);
        if (opts.Command == L"cook-vt")
            return RunCookVt(opts);
        if (opts.Command == L"cook-shaders")
            return RunCookShaders(opts);
        if (opts.Command == L"bake-lighting")
            return RunBakeLighting(opts);
        if (opts.Command == L"bake-probes")
            return RunBakeProbes(opts);

        std::fwprintf(stderr, L"Error: Unknown command '%ls'\n", opts.Command.c_str());
        PrintUsage();
        return 2;
    }

    int RunCookMesh(const BakerCliOptions& opts)
    {
        std::setvbuf(stdout, nullptr, _IONBF, 0);
        if (opts.InputPath.empty())
        {
            std::fwprintf(stderr, L"Error: cook-mesh requires --input <scene.gltf>\n");
            return 2;
        }

        const std::wstring outputMini = opts.OutputPath.empty()
            ? (Utility::RemoveExtension(opts.InputPath) + L".mini")
            : opts.OutputPath;

        if (!opts.ForceRebuild && std::filesystem::exists(outputMini))
        {
            std::wprintf(L"[cook-mesh] Output already exists (pass --force to overwrite): %ls\n", outputMini.c_str());
            return 0;
        }

        std::wprintf(L"[cook-mesh] CPU cook starting (no D3D12 device created): %ls\n", opts.InputPath.c_str());
        glTF::GltfAsset asset(opts.InputPath);
        if (!asset.IsValid())
        {
            std::fwprintf(stderr, L"Error: Failed to parse glTF asset: %ls\n", opts.InputPath.c_str());
            return 1;
        }

        Renderer::ModelData modelData;
        Renderer::GlobalStreamingContext streamCtx;
        if (!Renderer::BuildModel(modelData, asset, streamCtx))
        {
            std::fwprintf(stderr, L"Error: Renderer::BuildModel failed for: %ls\n", opts.InputPath.c_str());
            return 1;
        }

        if (!Renderer::FinalizeGeometryPacking(modelData, streamCtx))
        {
            std::fwprintf(stderr, L"Error: FinalizeGeometryPacking failed for: %ls\n", opts.InputPath.c_str());
            return 1;
        }

        if (!Renderer::SaveModel(outputMini, modelData, streamCtx))
        {
            std::fwprintf(stderr, L"Error: Failed to save .mini output: %ls\n", outputMini.c_str());
            return 1;
        }

        const std::vector<uint8_t> staticFlags = Renderer::ClassifyLightmapVsProbeInstances(modelData);
        const uint32_t pruned = Renderer::PruneFineLods(modelData, 0.0f);
        std::wprintf(
            L"[cook-mesh] Saved %ls (groups=%zu, pages=%zu, triangles=%llu, classifiedInstances=%zu, pruned=%u)\n",
            outputMini.c_str(),
            modelData.m_GroupInfos.size(),
            modelData.m_Pages.size(),
            static_cast<unsigned long long>(modelData.m_TriangleCount),
            staticFlags.size(),
            pruned);
        return 0;
    }

    int RunCookVt(const BakerCliOptions& opts)
    {
        std::setvbuf(stdout, nullptr, _IONBF, 0);
        if (opts.InputPath.empty())
        {
            std::fwprintf(stderr, L"Error: cook-vt requires --input <scene.gltf>\n");
            return 2;
        }

        const std::wstring outputVt = opts.OutputPath.empty()
            ? (Utility::RemoveExtension(opts.InputPath) + L".nyxvt")
            : opts.OutputPath;

        TextureCompressPolicy texPolicy;
        texPolicy.EncoderMode = opts.EncoderMode;
        texPolicy.Quality = opts.BcQuality;
        texPolicy.GpuTileChunkDim = opts.GpuChunkDim;
        texPolicy.MaxTextureDim = opts.MaxTexDim;
        SetTextureCompressPolicy(texPolicy);

        std::wprintf(L"[cook-vt] Texture cook starting (encoder=%d, quality=%d, chunk=%u, maxDim=%u): %ls\n",
            static_cast<int>(texPolicy.EncoderMode),
            static_cast<int>(texPolicy.Quality),
            texPolicy.GpuTileChunkDim,
            texPolicy.MaxTextureDim,
            opts.InputPath.c_str());
        glTF::GltfAsset asset(opts.InputPath, false);
        if (!asset.IsValid())
        {
            std::fwprintf(stderr, L"Error: Failed to parse glTF asset: %ls\n", opts.InputPath.c_str());
            return 1;
        }

        Renderer::ModelData modelData;
        if (!Renderer::ExtractGltfTextures(modelData, asset))
        {
            std::fwprintf(stderr, L"Error: Failed to extract scene textures from: %ls\n", opts.InputPath.c_str());
            return 1;
        }

        std::vector<std::wstring> wideTextureNames;
        wideTextureNames.reserve(modelData.m_TextureNames.size());
        for (const std::string& texName : modelData.m_TextureNames)
            wideTextureNames.push_back(Utility::UTF8ToWideString(texName));

        if (!CompileSceneTexturesToNyxVt(
                outputVt,
                asset.m_BasePath,
                wideTextureNames,
                modelData.m_TextureOptions,
                opts.ForceRebuild,
                true))
        {
            std::fwprintf(stderr, L"Error: CompileSceneTexturesToNyxVt failed for: %ls\n", outputVt.c_str());
            return 1;
        }

        std::wprintf(
            L"[cook-vt] Finished %ls (textures=%zu)\n",
            outputVt.c_str(),
            modelData.m_TextureNames.size());
        return 0;
    }

    int RunBakeLighting(const BakerCliOptions& opts)
    {
        std::setvbuf(stdout, nullptr, _IONBF, 0);
        std::wprintf(L"[bake-lighting] Initializing headless D3D12 (warp=%d)...\n", opts.UseWarp ? 1 : 0);
        if (!Graphics::InitializeHeadless(opts.UseWarp))
        {
            std::fwprintf(stderr, L"Error: Graphics::InitializeHeadless failed.\n");
            return 1;
        }
        const Graphics::DeviceCaps& caps = Graphics::GetDeviceCaps();
        PrintDeviceCapsSummary(caps);

        if (opts.ProbeOnly)
        {
            std::wprintf(L"[bake-lighting] Probe-only check succeeded.\n");
            Graphics::ShutdownHeadless();
            return 0;
        }

        if (opts.InputPath.empty())
        {
            std::fwprintf(stderr, L"Error: bake-lighting requires --input <scene.gltf> (or --probe-only)\n");
            Graphics::ShutdownHeadless();
            return 2;
        }

        const std::wstring miniPath = ResolveMiniPath(opts);
        Renderer::ProxyBvhBuilder bvhBuilder;
        Renderer::ProxySceneGeometry scene;
        if (!miniPath.empty())
        {
            std::wprintf(L"[bake-lighting] Extracting proxy geometry from .mini: %ls\n", miniPath.c_str());
            if (!bvhBuilder.ExtractProxyLodFromMini(miniPath, scene, opts.MaxProxyTris, opts.AtlasResolution, true))
            {
                std::fwprintf(stderr, L"Error: ProxyBvhBuilder::ExtractProxyLodFromMini failed.\n");
                Graphics::ShutdownHeadless();
                return 1;
            }
        }
        else
        {
            std::wprintf(L"[bake-lighting] Extracting proxy geometry from glTF: %ls\n", opts.InputPath.c_str());
            glTF::GltfAsset asset(opts.InputPath);
            if (!asset.IsValid())
            {
                std::fwprintf(stderr, L"Error: Failed to parse glTF asset: %ls\n", opts.InputPath.c_str());
                Graphics::ShutdownHeadless();
                return 1;
            }
            if (!bvhBuilder.ExtractProxyLodFromGltf(asset, scene, opts.MaxProxyTris, opts.AtlasResolution, true))
            {
                std::fwprintf(stderr, L"Error: ProxyBvhBuilder::ExtractProxyLodFromGltf failed.\n");
                Graphics::ShutdownHeadless();
                return 1;
            }
        }

        Renderer::Bvh4Blas blas;
        if (!bvhBuilder.Build4WideSahBlas(scene.Triangles, blas, 0.30f))
        {
            std::fwprintf(stderr, L"Error: Build4WideSahBlas failed.\n");
            Graphics::ShutdownHeadless();
            return 1;
        }

        Renderer::ComputeBvhRayTracer rayTracer;
        if (opts.UseWarp)
            rayTracer.SetForceCpuTraversal(true); // Deterministic fast execution under software WARP
        if (!rayTracer.BuildAccelStructure({}, { blas }, {}))
        {
            std::fwprintf(stderr, L"Error: ComputeBvhRayTracer::BuildAccelStructure failed.\n");
            Graphics::ShutdownHeadless();
            return 1;
        }

        const TextureBcQuality vlmBcQuality = opts.BcQualityExplicit ? opts.BcQuality : TextureBcQuality::Default;
        TextureCompressPolicy texPolicy;
        texPolicy.EncoderMode = opts.UseWarp ? TextureBcEncoderMode::CpuOnly : opts.EncoderMode;
        texPolicy.Quality = vlmBcQuality;
        texPolicy.GpuTileChunkDim = opts.GpuChunkDim;
        SetTextureCompressPolicy(texPolicy);

        Renderer::VlmBakeConfig cfg;
        cfg.AtlasResolution = opts.AtlasResolution;
        cfg.SamplesPerTexel = opts.SamplesPerTexel;
        cfg.BounceCount = opts.BounceCount;
        cfg.SunAngularDiameterDeg = opts.SunAngularDiameterDeg;
        cfg.BcQuality = vlmBcQuality;
        cfg.ParallelCpuBcEncode = (texPolicy.EncoderMode == TextureBcEncoderMode::CpuOnly);
        ComputeSunDirection(opts.SunAzimuthDeg, opts.SunElevationDeg, cfg.SunDirection);

        std::wprintf(
            L"[bake-lighting] Scene sourceTris=%u, proxyTris=%zu, bvh4Nodes=%zu, lmCharts=%u (cov=%.1f%%)\n",
            scene.SourceTriangleCount,
            scene.Triangles.size(),
            blas.Nodes.size(),
            scene.LmChartCount,
            scene.LmCoverageRatio * 100.0f);

        Renderer::VirtualLightmapBaker vlmBaker(&rayTracer);
        ComputeContext* gpuCtx = rayTracer.IsUsingGpuCompute() ? &ComputeContext::Begin(L"BakeLighting") : nullptr;
        std::wprintf(L"[bake-lighting] Stage 1: BakeFeedCacheBounces (gpu=%d)...\n", gpuCtx != nullptr ? 1 : 0);
        if (!vlmBaker.BakeFeedCacheBounces(gpuCtx, scene, blas, cfg))
        {
            std::fwprintf(stderr, L"Error: BakeFeedCacheBounces failed.\n");
            if (gpuCtx != nullptr)
                gpuCtx->Finish(true);
            rayTracer.ReleaseAccelStructure();
            Graphics::ShutdownHeadless();
            return 1;
        }

        std::wprintf(L"[bake-lighting] Stage 2: BakeMegaTextureTiles...\n");
        Renderer::VlmBakeStats stats;
        if (!vlmBaker.BakeMegaTextureTiles(gpuCtx, scene, blas, cfg, stats))
        {
            std::fwprintf(stderr, L"Error: BakeMegaTextureTiles failed.\n");
            if (gpuCtx != nullptr)
                gpuCtx->Finish(true);
            rayTracer.ReleaseAccelStructure();
            Graphics::ShutdownHeadless();
            return 1;
        }
        if (gpuCtx != nullptr)
            gpuCtx->Finish(true);

        std::wprintf(L"[bake-lighting] Stage 3: Denoise, Dilate & Prune...\n");
        vlmBaker.DenoiseAndDilateCharts(12u);
        stats.PrunedFlatTiles = vlmBaker.PruneFlatTilesToStaticMinMip();
        stats.TotalTiles = vlmBaker.GetMinMipWidth() * vlmBaker.GetMinMipHeight();

        const std::wstring manifestMiniPath = !miniPath.empty()
            ? miniPath
            : (Utility::RemoveExtension(opts.InputPath) + L".mini");
        const std::wstring vlmPath = opts.OutputPath.empty()
            ? (Utility::RemoveExtension(opts.InputPath) + L".vlm.nyxvt")
            : opts.OutputPath;
        const std::wstring manifestPath = Renderer::SceneManifest::GetDefaultManifestPathForAsset(opts.InputPath);

        std::wprintf(L"[bake-lighting] Stage 4: ExportNyxVtAndManifest -> %ls\n", vlmPath.c_str());
        std::string exportErr;
        if (!vlmBaker.ExportNyxVtAndManifest(vlmPath, manifestPath, manifestMiniPath, cfg, { 1u }, &exportErr))
        {
            std::fwprintf(stderr, L"Error: ExportNyxVtAndManifest failed: %hs\n", exportErr.c_str());
            rayTracer.ReleaseAccelStructure();
            Graphics::ShutdownHeadless();
            return 1;
        }

        std::wprintf(
            L"[bake-lighting] Exported %ls (occupiedTexels=%u, tiles=%u, prunedFlat=%u, rays=%llu, meanSunVis=%.3f, meanLuma=%.3f, time=%.2fs)\n",
            vlmPath.c_str(),
            stats.OccupiedTexels,
            stats.TotalTiles,
            stats.PrunedFlatTiles,
            static_cast<unsigned long long>(stats.TotalRaysTraced),
            stats.MeanSunVisibility,
            stats.MeanIrradianceLuma,
            stats.BakeSeconds);

        if (opts.VerifyRuntime)
        {
            Renderer::SceneManifest manifest;
            if (!manifest.LoadFromJson(manifestPath))
            {
                std::fwprintf(stderr, L"Error: Failed to reload manifest for runtime verification.\n");
                rayTracer.ReleaseAccelStructure();
                Graphics::ShutdownHeadless();
                return 1;
            }

            Renderer::VirtualLightmapSystem vlmRuntime;
            std::string loadErr;
            if (!vlmRuntime.LoadBakedLightArchive(vlmPath, manifest, &loadErr))
            {
                std::fwprintf(stderr, L"Error: VirtualLightmapSystem::LoadBakedLightArchive failed: %hs\n", loadErr.c_str());
                rayTracer.ReleaseAccelStructure();
                Graphics::ShutdownHeadless();
                return 1;
            }

            Renderer::DirectionalSunParams sunParams;
            sunParams.Direction = Math::Vector3(cfg.SunDirection[0], cfg.SunDirection[1], cfg.SunDirection[2]);
            sunParams.AngularDiameterDeg = cfg.SunAngularDiameterDeg;
            Renderer::LightingPolicy policy;
            policy.SetMode(Renderer::LightingMode::Hybrid);

            Graphics::DeviceCaps runtimeCaps = caps;
            runtimeCaps.Tier = Graphics::FeatureTier::Compatibility;
            const Renderer::LightingMode matchedMode = policy.ResolveMode(runtimeCaps, &manifest, sunParams, manifest.MiniAssetHash);

            sunParams.Direction = Math::Vector3(0.0f, -0.5f, 0.866f);
            const Renderer::LightingMode divergedMode = policy.ResolveMode(runtimeCaps, &manifest, sunParams, manifest.MiniAssetHash);

            std::wprintf(
                L"[verify-runtime] VLM loaded (pairId=0, border=%u, minMip=%ux%u) | matched=%hs | diverged=%hs (%hs)\n",
                static_cast<unsigned>(vlmRuntime.GetLightingHeader().TileBorderTexels),
                vlmRuntime.GetLightingHeader().StaticMinMipWidth,
                vlmRuntime.GetLightingHeader().StaticMinMipHeight,
                Renderer::LightingModeToString(matchedMode),
                Renderer::LightingModeToString(divergedMode),
                policy.FallbackReason.c_str());

            vlmRuntime.Shutdown();
        }

        rayTracer.ReleaseAccelStructure();
        Graphics::ShutdownHeadless();
        return 0;
    }

    int RunBakeProbes(const BakerCliOptions& opts)
    {
        std::setvbuf(stdout, nullptr, _IONBF, 0);
        std::wprintf(L"[bake-probes] Initializing headless D3D12 (warp=%d)...\n", opts.UseWarp ? 1 : 0);
        if (!Graphics::InitializeHeadless(opts.UseWarp))
        {
            std::fwprintf(stderr, L"Error: Graphics::InitializeHeadless failed.\n");
            return 1;
        }
        const Graphics::DeviceCaps& caps = Graphics::GetDeviceCaps();
        PrintDeviceCapsSummary(caps);

        if (opts.ProbeOnly)
        {
            std::wprintf(L"[bake-probes] Probe-only check succeeded.\n");
            Graphics::ShutdownHeadless();
            return 0;
        }

        if (opts.InputPath.empty())
        {
            std::fwprintf(stderr, L"Error: bake-probes requires --input <scene.gltf> (or --probe-only)\n");
            Graphics::ShutdownHeadless();
            return 2;
        }

        const std::wstring miniPath = ResolveMiniPath(opts);
        Renderer::ProxyBvhBuilder bvhBuilder;
        Renderer::ProxySceneGeometry scene;
        if (!miniPath.empty())
        {
            std::wprintf(L"[bake-probes] Extracting proxy geometry from .mini: %ls\n", miniPath.c_str());
            if (!bvhBuilder.ExtractProxyLodFromMini(miniPath, scene, opts.MaxProxyTris, opts.AtlasResolution, false))
            {
                std::fwprintf(stderr, L"Error: ProxyBvhBuilder::ExtractProxyLodFromMini failed.\n");
                Graphics::ShutdownHeadless();
                return 1;
            }
        }
        else
        {
            std::wprintf(L"[bake-probes] Extracting proxy geometry from glTF: %ls\n", opts.InputPath.c_str());
            glTF::GltfAsset asset(opts.InputPath);
            if (!asset.IsValid())
            {
                std::fwprintf(stderr, L"Error: Failed to parse glTF asset: %ls\n", opts.InputPath.c_str());
                Graphics::ShutdownHeadless();
                return 1;
            }
            if (!bvhBuilder.ExtractProxyLodFromGltf(asset, scene, opts.MaxProxyTris, opts.AtlasResolution, false))
            {
                Graphics::ShutdownHeadless();
                return 1;
            }
        }

        Renderer::Bvh4Blas blas;
        if (!bvhBuilder.Build4WideSahBlas(scene.Triangles, blas, 0.30f))
        {
            Graphics::ShutdownHeadless();
            return 1;
        }

        Renderer::ComputeBvhRayTracer rayTracer;
        if (opts.UseWarp)
            rayTracer.SetForceCpuTraversal(true);
        if (!rayTracer.BuildAccelStructure({}, { blas }, {}))
        {
            Graphics::ShutdownHeadless();
            return 1;
        }

        Renderer::ProbeBakeConfig cfg;
        const uint32_t gDim = std::max(2u, opts.ProbeGridDim);
        cfg.GridDim[0] = gDim;
        cfg.GridDim[1] = std::clamp(gDim / 3u, 2u, 6u);
        cfg.GridDim[2] = gDim;
        cfg.SamplesPerProbe = std::max(16u, opts.SamplesPerTexel);
        ComputeSunDirection(opts.SunAzimuthDeg, opts.SunElevationDeg, cfg.SunDirection);

        std::wprintf(
            L"[bake-probes] Scene sourceTris=%u, proxyTris=%zu, bvh4Nodes=%zu, grid=%ux%ux%u\n",
            scene.SourceTriangleCount,
            scene.Triangles.size(),
            blas.Nodes.size(),
            cfg.GridDim[0],
            cfg.GridDim[1],
            cfg.GridDim[2]);

        Renderer::PathTracedProbeBaker probeBaker(&rayTracer);
        probeBaker.RelocateTrappedProbes(scene, blas, cfg);

        ComputeContext* gpuCtx = rayTracer.IsUsingGpuCompute() ? &ComputeContext::Begin(L"BakeProbes") : nullptr;
        const bool baked = probeBaker.BakeIrradianceSh9Grid(gpuCtx, scene, blas, cfg);
        if (gpuCtx != nullptr)
            gpuCtx->Finish(true);

        if (!baked)
        {
            std::fwprintf(stderr, L"Error: BakeIrradianceSh9Grid failed.\n");
            rayTracer.ReleaseAccelStructure();
            Graphics::ShutdownHeadless();
            return 1;
        }

        const std::wstring probePath = opts.OutputPath.empty()
            ? (Utility::RemoveExtension(opts.InputPath) + L".probes.bin")
            : opts.OutputPath;
        std::string exportErr;
        if (!probeBaker.ExportProbeArchive(probePath, &exportErr))
        {
            std::fwprintf(stderr, L"Error: ExportProbeArchive failed: %hs\n", exportErr.c_str());
            rayTracer.ReleaseAccelStructure();
            Graphics::ShutdownHeadless();
            return 1;
        }

        const std::wstring manifestPath = Renderer::SceneManifest::GetDefaultManifestPathForAsset(opts.InputPath);
        Renderer::SceneManifest manifest;
        manifest.LoadFromJson(manifestPath);
        manifest.ProbeArchiveHash = Renderer::SceneManifest::ComputeFileQuickHash(probePath);
        if (manifest.MiniAssetHash.empty())
            manifest.MiniAssetHash = "proxy_gltf_bake";
        manifest.SaveToJson(manifestPath);

        std::wprintf(
            L"[bake-probes] Saved %ls (probes=%zu, relocated=%u)\n",
            probePath.c_str(),
            probeBaker.GetProbes().size(),
            probeBaker.GetRelocatedProbeCount());

        if (opts.VerifyRuntime)
        {
            Renderer::ProbeVolumeSystem probeRuntime;
            std::string loadErr;
            if (!probeRuntime.LoadProbeArchive(probePath, &loadErr))
            {
                std::fwprintf(stderr, L"Error: ProbeVolumeSystem::LoadProbeArchive failed: %hs\n", loadErr.c_str());
                rayTracer.ReleaseAccelStructure();
                Graphics::ShutdownHeadless();
                return 1;
            }
            std::wprintf(
                L"[verify-runtime] ProbeVolumeSystem loaded (%u SH9 probes)\n",
                probeRuntime.GetIrradianceGrid()->GetProbeCount());
            probeRuntime.Shutdown();
        }

        rayTracer.ReleaseAccelStructure();
        Graphics::ShutdownHeadless();
        return 0;
    }

    int RunCookShaders(const BakerCliOptions& opts)
    {
#if defined(NYX_ENABLE_RUNTIME_SLANG) && !NYX_ENABLE_RUNTIME_SLANG
        (void)opts;
        std::fwprintf(stderr, L"Error: cook-shaders requires an x64 build with runtime Slang enabled.\n");
        return 2;
#else
        std::setvbuf(stdout, nullptr, _IONBF, 0);
        const std::wstring outPath = opts.OutputPath.empty() ? L"Shaders_sm62.nyxshdr" : opts.OutputPath;
        std::wprintf(L"[cook-shaders] Initializing headless D3D12 (warp=%d) -> %ls\n", opts.UseWarp ? 1 : 0, outPath.c_str());
        if (!Graphics::InitializeHeadless(opts.UseWarp))
        {
            std::fwprintf(stderr, L"Error: Graphics::InitializeHeadless failed.\n");
            return 1;
        }

        SamplerDesc defaultSamplerDesc;
        defaultSamplerDesc.MaxAnisotropy = 8;

        SamplerDesc linearSamplerDesc;
        linearSamplerDesc.Filter = D3D12_FILTER_MIN_MAG_MIP_LINEAR;
        linearSamplerDesc.SetTextureAddressMode(D3D12_TEXTURE_ADDRESS_MODE_CLAMP);

        SamplerDesc pointSamplerDesc;
        pointSamplerDesc.Filter = D3D12_FILTER_MIN_MAG_MIP_POINT;
        pointSamplerDesc.SetTextureAddressMode(D3D12_TEXTURE_ADDRESS_MODE_CLAMP);

        SamplerDesc cubeMapSamplerDesc;
        cubeMapSamplerDesc.MaxAnisotropy = 8;

        std::vector<std::pair<const char*, ProgramDesc>> descs;
        auto addCompute = [&](const char* name, const char* relPath, const char* entry, ProgramUtils::BindlessMode mode)
        {
            ProgramDesc d = ProgramUtils::MakeComputeDesc(Renderer::GetModelShaderPath(relPath), entry, mode);
            ProgramUtils::ConfigureSm62Desc(d);
            descs.emplace_back(name, std::move(d));
            return &descs.back().second;
        };
        auto addGraphics = [&](const char* name, const char* relPath, const char* vs, const char* ps, ProgramUtils::BindlessMode mode)
        {
            ProgramDesc d = ProgramUtils::MakeGraphicsDesc(Renderer::GetModelShaderPath(relPath), vs, ps, mode);
            ProgramUtils::ConfigureSm62Desc(d);
            descs.emplace_back(name, std::move(d));
            return &descs.back().second;
        };

        for (uint32_t passIndex = 0; passIndex < 2; ++passIndex)
        {
            ProgramDesc* d = addCompute(
                passIndex == 0 ? "InstanceCull Pass 0" : "InstanceCull Pass 1",
                "VirtualGeometry/InstanceCull.slang", "computeMain", ProgramUtils::BindlessMode::ResourceHeap);
            d->AddDefine("INSTANCE_CULL_PASS_INDEX", std::to_string(passIndex));
            d->AddStaticSampler("g_HZBSampler", pointSamplerDesc);
        }
        {
            ProgramDesc* d = addCompute("InstanceCull NoHZB",
                "VirtualGeometry/InstanceCull.slang", "computeMain", ProgramUtils::BindlessMode::ResourceHeap);
            d->AddDefine("DISABLE_HZB_CULL");
        }
        {
            ProgramDesc* d = addCompute("BfsDagCull BeginPass", "VirtualGeometry/BfsDagCull.slang", "bfsBeginPassMain", ProgramUtils::BindlessMode::None);
            d->AddRootBufferUAV("g_TaskQueueStateUAV");
        }
        {
            ProgramDesc* d = addCompute("BfsDagCull AdvanceLevel", "VirtualGeometry/BfsDagCull.slang", "bfsAdvanceLevelMain", ProgramUtils::BindlessMode::None);
            d->AddRootBufferUAV("g_TaskQueueStateUAV");
        }
        {
            ProgramDesc* d = addCompute("BfsDagCull ExpandNodes", "VirtualGeometry/BfsDagCull.slang", "bfsExpandNodesMain", ProgramUtils::BindlessMode::ResourceHeap);
            d->AddRootBufferUAV("g_TaskQueueStateUAV");
            d->AddRootBufferUAV("g_TaskQueueUAV");
            d->AddRootBufferUAV("g_CandidateMeshletUAV");
            d->AddRootBufferUAV("g_VisibleMeshletUAV");
        }
        {
            ProgramDesc* d = addCompute("BfsDagCull CullMeshlets", "VirtualGeometry/BfsDagCull.slang", "bfsCullMeshletsMain", ProgramUtils::BindlessMode::ResourceHeap);
            d->AddRootBufferUAV("g_TaskQueueStateUAV");
            d->AddRootBufferUAV("g_TaskQueueUAV");
            d->AddRootBufferUAV("g_CandidateMeshletUAV");
            d->AddRootBufferUAV("g_VisibleMeshletUAV");
        }
        {
            ProgramDesc* d = addCompute("BfsDagCull BuildDrawArgs", "VirtualGeometry/BfsDagCull.slang", "buildDrawInstancedArgsMain", ProgramUtils::BindlessMode::None);
            d->AddRootBufferSRV("g_TaskQueueStateSRV");
            d->AddRootBufferUAV("g_DrawInstancedArgsUAV");
        }
        addGraphics("VBufferVS Opaque", "VirtualGeometry/VBufferVS.slang", "vertexMain", "pixelMain", ProgramUtils::BindlessMode::ResourceAndSamplerHeap);
        {
            ProgramDesc* d = addGraphics("VBufferVS AlphaTest", "VirtualGeometry/VBufferVS.slang", "vertexMain", "pixelMain", ProgramUtils::BindlessMode::ResourceAndSamplerHeap);
            d->AddDefine("ALPHA_TEST", "1");
        }
        {
            ProgramDesc* d = addGraphics("VBufferVS DepthOnly", "VirtualGeometry/VBufferVS.slang", "vertexMain", "depthPixelMain", ProgramUtils::BindlessMode::ResourceAndSamplerHeap);
            d->AddDefine("DEPTH_ONLY", "1");
        }
        {
            ProgramDesc* d = addCompute("ResolveVBufferToGBuffer 32bit",
                "VirtualGeometry/ResolveVBufferToGBuffer.slang", "computeMain", ProgramUtils::BindlessMode::ResourceAndSamplerHeap);
            d->AddDefine("VISBUFFER_32BIT", "1");
        }
        {
            ProgramDesc* d = addCompute("ObjectVelocity 32bit",
                "VirtualGeometry/ObjectVelocity.slang", "computeMain", ProgramUtils::BindlessMode::None);
            d->AddDefine("VISBUFFER_32BIT", "1");
            d->AddRootBufferSRV("g_ObjectMotion");
            d->AddRootBufferSRV("g_Instances");
            d->AddRootBufferSRV("g_VisibleMeshlets");
        }
        {
            ProgramDesc* d = addGraphics("Skybox",
                "Lighting/Skybox.slang", "vertexMain", "pixelMain", ProgramUtils::BindlessMode::ResourceHeap);
            d->AddStaticSampler("g_SkyboxSampler", defaultSamplerDesc, D3D12_SHADER_VISIBILITY_PIXEL);
        }
        {
            ProgramDesc* d = addCompute("DeferredLighting SM62",
                "Lighting/DeferredLighting.slang", "computeMain", ProgramUtils::BindlessMode::ResourceHeap);
            d->AddDefine("HYBRID_DYNAMIC_LIGHTS", "1");
            d->AddDefine("BAKED_LIGHTING", "1");
            d->AddRootBufferSRV("g_Sh9ProbeGrid");
            d->AddStaticSampler("shadowSampler", Graphics::SamplerShadowDesc);
            d->AddStaticSampler("cubeMapSampler", cubeMapSamplerDesc);
            d->AddStaticSampler("linearSampler", linearSamplerDesc);
        }
        {
            ProgramDesc* d = addGraphics("ProbeSphereDebug",
                "Lighting/ProbeSphereDebug.slang", "vertexMain", "pixelMain", ProgramUtils::BindlessMode::None);
            d->AddRootBufferSRV("g_Sh9ProbeGrid");
        }
        {
            ProgramDesc* d = addCompute("Trace4WideBvh", "Baker/Trace4WideBvh.slang", "computeMain", ProgramUtils::BindlessMode::None);
            d->AddRootBufferSRV("g_Bvh4Nodes");
            d->AddRootBufferSRV("g_Bvh4Triangles");
            d->AddRootBufferSRV("g_RayQueue");
            d->AddRootBufferUAV("g_HitQueue");
        }

        RuntimeSlangBackend compiler;
        std::unordered_map<std::string, std::shared_ptr<Program>> compiled;
        uint64_t nextId = 1u;
        for (const auto& item : descs)
        {
            std::string buildLog;
            std::shared_ptr<Program> prog = compiler.BuildOrLoadProgram(item.second, nextId++, buildLog);
            if (!prog)
            {
                std::fwprintf(stderr, L"[cook-shaders] FAILED %hs:\n%hs\n", item.first, buildLog.c_str());
                Graphics::ShutdownHeadless();
                return 1;
            }
            std::wprintf(L"[cook-shaders] Compiled OK: %hs\n", item.first);
            compiled[item.second.GetCacheKey()] = std::move(prog);
        }

        const std::filesystem::path outFsPath(outPath);
        if (outFsPath.has_parent_path())
        {
            std::error_code ec;
            std::filesystem::create_directories(outFsPath.parent_path(), ec);
        }

        std::string exportErr;
        if (!compiler.ExportPermutationArchive(compiled, outFsPath.string(), &exportErr))
        {
            std::fwprintf(stderr, L"Error: ExportPermutationArchive failed: %hs\n", exportErr.c_str());
            Graphics::ShutdownHeadless();
            return 1;
        }

        std::wprintf(L"[cook-shaders] Exported %zu SM 6.2 shader permutations to %ls\n",
            compiled.size(), outPath.c_str());
        Graphics::ShutdownHeadless();
        return 0;
#endif
    }
};

int wmain(int argc, wchar_t** argv)
{
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    const HRESULT hrCom = CoInitializeEx(nullptr, COINIT_MULTITHREADED);

    BakerCliOptions opts;
    if (!ParseOptions(argc, argv, opts))
    {
        PrintUsage();
        if (SUCCEEDED(hrCom))
            CoUninitialize();
        return (argc < 2) ? 2 : 0;
    }

    int exitCode = 1;
    try
    {
        NyxBakerCLI cli;
        exitCode = cli.Run(opts);
    }
    catch (const std::exception& ex)
    {
        std::fwprintf(stderr, L"Fatal exception: %hs\n", ex.what());
        exitCode = 1;
    }
    catch (...)
    {
        std::fwprintf(stderr, L"Fatal unknown exception.\n");
        exitCode = 1;
    }
    if (SUCCEEDED(hrCom))
        CoUninitialize();
    return exitCode;
}
