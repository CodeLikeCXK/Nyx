# Nyx Toaster 架构与离线烘焙 / 运行时渲染工作流指南

> **版本**: `2.0.0` · **目标硬件基线**: Windows x64 (`SM 6.6 Full`) & Windows ARM64 / Snapdragon 8cx Gen 3 (`SM 6.2 Compatibility / Baker`)  
> **相关文档与工具**: [ToasterArchitectureUML.md](file:///C:/Nyx/docs/ToasterArchitectureUML.md) · [toaster_architecture_spec.json](file:///C:/Nyx/docs/toaster_architecture_spec.json) · [UmlCodeAuditReport.md](file:///C:/Nyx/docs/UmlCodeAuditReport.md) · [uml_sync.py](file:///C:/Nyx/Scripts/uml_sync.py)

---

## 1. UML 架构图

### 1.1 图例说明

| 标记 (`Stereotype`) | 状态 | 颜色 | 含义 |
| :--- | :--- | :--- | :--- |
| `<<NEW - Px>>` | `new` | `#e8f5e9` (绿) | 为 Toaster / 无头烘焙 / SM 6.2 新增的类或工具 |
| `<<IFACE - Px>>` | `interface` | `#e3f2fd` (蓝虚线) | 解耦 Full (SM 6.6) 与 Compatibility (SM 6.2) 后端的抽象接口 |
| `<<MOD - Px>>` | `modified` | `#fff3e0` (橙) | 在原 Nyx 引擎基础上进行针对性改造的模块 |
| `<<KEEP>>` | `retained` | `#f5f5f5` (灰) | 保留的原有子系统（Full 档位路径与离线校验工具） |
| `<<REMOVE - Px>>` | `removed` | `#ffebee` (红虚线) | 已剥离的废弃依赖或不兼容 SM 6.2 的死引用 |

### 1.2 系统类图（UML Class Diagram）

```mermaid
classDiagram
    direction TB

    namespace Apps {
        class SceneViewer {
            <<MOD - P0>>
            -bool m_PrebuiltOnly
            -LightingPolicy m_LightingPolicy
            -SceneManifest m_Manifest
            +Startup()
            +Update(deltaT)
            +RenderScene()
            +ReloadModel(filePath, useOrbit, instanceCount)
        }
        class NyxBakerCLI {
            <<NEW - P0>>
            -DeviceCaps m_Caps
            -bool m_UseCpuOnly
            +RunCookMesh(args) int
            +RunCookVt(args) int
            +RunBakeLighting(args) int
            +RunBakeProbes(args) int
        }
        class LegacyZlibDep {
            <<REMOVE - P0>>
            -pkg zlib-msvc-x64 (dead)
            +RemoveDeadPackageRef()
        }
    }

    namespace Core_RHI_Platform {
        class GraphicsCore {
            <<MOD - P0>>
            +ID3D12Device2* g_Device
            +DeviceCaps g_DeviceCaps
            +Initialize(RequireDXRSupport)
            +InitializeHeadless(useWarp)
            +GetDeviceCaps() DeviceCaps
            +Shutdown()
        }
        class DeviceCaps {
            <<NEW - P0>>
            +FeatureTier Tier
            +D3D_SHADER_MODEL HighestShaderModel
            +D3D12_RESOURCE_BINDING_TIER ResourceBindingTier
            +D3D12_TILED_RESOURCES_TIER TiledResourcesTier
            +D3D12_SAMPLER_FEEDBACK_TIER SamplerFeedbackTier
            +bool MeshShaderSupported
            +bool Int64AtomicSupported
            +bool IsUMA
            +ProbeDeviceCaps(device, adapter) DeviceCaps
            +SelectFeatureTier(caps) FeatureTier
        }
        class SimdPlatform {
            <<NEW - P0>>
            +MemCopyNonTemporal(dst, src, size)
            +FloatToHalf(value) uint16_t
            +HalfToFloat(value) float
            +Crc32Hash(data, size, seed) size_t
            +BitScanForward32(mask) uint32_t
        }
        class GpuMemory {
            <<MOD - P1>>
            +Pool VgGeometryChunks
            +Pool VtPhysicalTilePool
            +Pool VlmPhysicalTilePool
            +Pool ProbeVolumePool
            +Initialize(device, adapter)
            +ApplyUmaBudgetCaps(caps)
            +GetMemorySnapshot(outSnapshot)
        }
        class NyxVtContainer {
            <<MOD - P2>>
            +uint32_t Version
            +uint16_t TileBorderTexels
            +uint32_t LockstepPairTexId
            +uint64_t LightingHeaderOffset
            +Open(path, outError)
            +ReadTileWithBorder(texId, mip, tileIdx)
            +ReadStaticMinMipMap(texId)
            +ReadLockstepTilePair(pairId, mip, tileIdx)
        }
        class DirectXTexBcEncoder {
            <<MOD - P2>>
            -GpuBcEncoderState g_GpuBcEncoder
            -TextureCompressPolicy g_CompressPolicy
            +CompressTexture(src, format, dst)
            +CompressImageGpuChunked(src, chunkDim, dst)
            +EncodeVlmTilesBc6hBc7(tiles, parallelCpuFallback)
        }
        class ProgressReporter {
            <<NEW - P2>>
            -bool m_IsTty
            -double m_TotalWork
            -double m_NonTtyHeartbeatSec
            +Update(doneWork, detail, force)
            +LogMessage(message)
            +Finish(summary)
        }
    }

    namespace Core_ShaderCompiler {
        class IShaderBackend {
            <<IFACE - P0>>
            +BuildOrLoadProgram(desc, outLog)* shared_ptr~Program~
        }
        class RuntimeSlangBackend {
            <<NEW - P0>>
            -ComPtr~IGlobalSession~ m_GlobalSession
            +BuildOrLoadProgram(desc, outLog) shared_ptr~Program~ override
            +ExportPermutationArchive(manifestPath)
        }
        class PrecompiledDxilBackend {
            <<NEW - P0>>
            -ShaderArchiveHeader m_ArchiveHeader
            -unordered_map~string, DxilEntry~ m_Entries
            +BuildOrLoadProgram(desc, outLog) shared_ptr~Program~ override
            +DeserializeReflectionAndRootSig(entry)
        }
        class ProgramManager {
            <<MOD - P0>>
            -unique_ptr~IShaderBackend~ m_Backend
            -unordered_map~string, shared_ptr~Program~~ m_Cache
            +GetProgram(desc, outLog) shared_ptr~Program~
            +SetShaderBackend(backend)
            +BuildUnboundedTableRootSig(bindings)
        }
        class ProgramBinder {
            <<MOD - P0>>
            -const Program& m_Program
            -BindlessSlot m_UnboundedTableSlot
            +SetRootSignature()
            +Apply()
            +SerializeReflection(stream)
        }
    }

    namespace Model_LightingPolicy {
        class LightingPolicy {
            <<NEW - P0>>
            +LightingMode Mode = Hybrid
            +bool EnableDynamicLocalLights
            +bool EnableCharacterContactAO
            +string FallbackReason
            +ResolveMode(caps, manifest, sunParams) LightingMode
            +SetMode(mode)
            +RequiresPsoRebuild() bool
        }
        class SceneManifest {
            <<NEW - P0>>
            +uint64_t MiniAssetHash
            +uint64_t VlmArchiveHash
            +uint64_t ProbeArchiveHash
            +Vector3 BakedSunDirection
            +Vector3 BakedSunColor
            +float BakedSunAngularDiameter
            +float BakedSunToSkyRatio
            +vector~uint8_t~ StaticInstanceFlags
            +LoadFromJson(path) bool
            +SaveToJson(path) bool
            +ValidateAgainstScene(sunParams, miniHash) bool
        }
        class DynamicLocalLightArray {
            <<NEW - P1>>
            +static constexpr uint32_t kMaxHybridDynamicLights = 16
            -LightData m_Lights[16]
            +PushFrameLight(lightData)
            +BindConstantBuffer(binder)
        }
    }

    namespace Model_Rendering_SM62 {
        class Renderer {
            <<MOD - P1>>
            -unique_ptr~IDagCuller~ s_DagCuller
            -unique_ptr~IVisBufferRasterizer~ s_VisRasterizer
            -unique_ptr~IShadowBackend~ s_ShadowBackend
            +ConfigureBackends(caps, policy)
            +RenderVisibility(ctx, view, frame)
            +ResolveVBufferToGBuffer(ctx, view, frame)
        }
        class IDagCuller {
            <<IFACE - P1>>
            +CullScene(ctx, view, hzb, passIdx)* void
        }
        class PersistentDagCuller {
            <<KEEP>>
            -ComputePSO m_DAGCullPSO[2]
            +CullScene(ctx, view, hzb, passIdx) override
        }
        class BfsIndirectDagCuller {
            <<NEW - P1>>
            -uint32_t m_MaxBvhDepth
            -uint32_t m_MaxCandidateMeshlets
            -uint32_t m_MaxVisibleMeshlets
            +CullScene(ctx, view, hzb, passIdx) override
            +EmitDrawInstancedArgs(ctx)
        }
        class IVisBufferRasterizer {
            <<IFACE - P1>>
            +RasterizeVisibility(ctx, view, frame, passIdx)* void
        }
        class MeshShaderVisRasterizer {
            <<KEEP>>
            -MeshShaderPSO m_VBufferMeshPSO[2]
            +RasterizeVisibility(ctx, view, frame, passIdx) override
            +ExportDepth(ctx)
        }
        class VertexPullingVisRasterizer {
            <<NEW - P1>>
            -ColorBuffer m_VisBufferR32
            -GraphicsPSO m_OpaqueVsPsPSO
            -GraphicsPSO m_AlphaTestVsPsPSO
            -CommandSignature m_DrawIndirectSig
            +RasterizeVisibility(ctx, view, frame, passIdx) override
            -SplitAlphaTestQueue(ctx)
        }
        class ObjectVelocityPass {
            <<MOD - P1>>
            +Texture2D~uint~ g_VBufferR32
            +Texture2D~float~ g_SceneDepth
            +ResolveVBufferToGBuffer()
            +ComputeObjectVelocity()
        }
        class IShadowBackend {
            <<IFACE - P1>>
            +PrepareShadowViews(ctx, view, sun)* void
            +RenderShadows(ctx, frame)* void
            +BindSamplingResources(ctx, binder)* void
        }
        class VsmShadowBackend {
            <<MOD - P1>>
            -uint32_t m_PhysicalPoolPages
            +PrepareShadowViews(ctx, view, sun) override
            +RenderShadows(ctx, frame) override
            +BindSamplingResources(ctx, binder) override
        }
        class CsmShadowBackend {
            <<NEW - P1>>
            -uint32_t m_CascadeCount
            -ShadowBuffer m_CascadeAtlas1024
            -bool m_DynamicCastersOnly
            +PrepareShadowViews(ctx, view, sun) override
            +RenderShadows(ctx, frame) override
            +BindSamplingResources(ctx, binder) override
        }
        class Reconstruction {
            <<MOD - P1>>
            -DlssBackend m_Dlss
            -SpatialUpscalerBackend m_SpatialUpscaler
            +PrepareFrame(output, nativeDebugView)
            +Render(hasScene)
            +SelectUpscalerByCaps(caps)
        }
        class SpatialUpscalerBackend {
            <<NEW - P1>>
            -ComputePSO m_EasuPSO
            -ComputePSO m_RcasPSO
            +Initialize()
            +UpscaleAndSharpen(ctx, srcColor, dstColor)
        }
    }

    namespace Model_Streaming_VT {
        class GeometryStreaming {
            <<MOD - P1>>
            +const uint32_t kPageSizeInBytes = 256 KiB
            +uint32_t RuntimeChunkSizeBytes = 8-16 MiB
            +uint32_t MaxUploadPagesPerFrame
            +Initialize(model)
            +ConfigureChunkBudget(caps)
            +Update(frameIndex)
        }
        class TextureStreaming {
            <<MOD - P1>>
            -unique_ptr~IVtSystem~ s_VtSystem
            -uint32_t s_UploadRingBytes
            +InitializeSceneStreaming(model, caps)
            +UpdateSceneStreaming(ctx)
            +RegisterLockstepVlmStack(vlm)
        }
        class IVtSystem {
            <<IFACE - P1>>
            +BeginFeedbackCapture(ctx)* void
            +ResolveFeedbackAndStream(ctx)* void
            +MapLockstepTilePair(pairId, mip, tileIdx)* bool
        }
        class FullHardwareVtSystem {
            <<MOD - P1>>
            -vector~SparseTexture~ m_SparseTextures
            -FeedbackCollector m_HardwareFeedback
            +BeginFeedbackCapture(ctx) override
            +ResolveFeedbackAndStream(ctx) override
            +MapLockstepTilePair(pairId, mip, tileIdx) override
        }
        class ToasterSoftwareVtSystem {
            <<NEW - P1>>
            -ColorBuffer m_PageTableR16G16
            -ColorBuffer m_PhysicalAtlasPool
            -ByteAddressBuffer m_SwFeedbackMaskUAV
            -uint32_t m_TileBorderPx = 4
            +BeginFeedbackCapture(ctx) override
            +ResolveFeedbackAndStream(ctx) override
            +MapLockstepTilePair(pairId, mip, tileIdx) override
        }
    }

    namespace Model_BakedGI_Runtime {
        class VirtualLightmapSystem {
            <<NEW - P2>>
            -shared_ptr~NyxVtContainer~ m_VlmContainer
            -TextureRef m_StaticMinMipMap
            -uint32_t m_LockstepPairId
            -uint32_t m_PoolCapMiB
            +LoadBakedLightArchive(vlmPath, manifest) bool
            +BindToResolvePass(binder)
            +Shutdown()
        }
        class ProbeVolumeSystem {
            <<NEW - P2>>
            -unique_ptr~IrradianceProbeGrid~ m_IrradianceGrid
            -unique_ptr~LocalReflectionProbeArray~ m_ReflectionProbes
            +LoadProbeArchive(probePath) bool
            +BindToLightingPass(binder)
            +EvaluateDynamicObjectLighting()
        }
        class IrradianceProbeGrid {
            <<NEW - P2>>
            -StructuredBuffer m_Sh9ProbeBuffer
            -Texture2D m_ChebyshevDepthAtlas_P3
            -Vector3 m_GridOrigin
            -Vector3 m_CellSpacing
            +UploadSh9Grid(data)
            +BindShaderResources(binder)
        }
        class LocalReflectionProbeArray {
            <<NEW - P3>>
            -TextureRef m_SpecularCubeArrayBC6H
            -StructuredBuffer m_ParallaxBounds
            +UploadCubeArray(data)
            +BindShaderResources(binder)
        }
    }

    namespace Model_OfflineBaker {
        class ModelConvert {
            <<MOD - P2>>
            -ToasterCookOptions m_Options
            +BuildModel(modelData, asset, streamCtx)
            +PruneFineLods(minGeomError)
            +ClassifyLightmapVsProbeInstances()
        }
        class MeshletBuilder {
            <<MOD - P2>>
            -int32_t LmUvMinExponent
            +BuildGeometry(buildArgs)
            +BuildVertexLocksWithLmUvSeams()
        }
        class LightmapUvGenerator {
            <<NEW - P2>>
            -uint32_t m_TileBorderPx = 4
            -float m_TexelsPerMeter
            +GenerateNonOverlappingLmUv(meshData) bool
            +PackMortonAlignedCharts(charts, blockAlign4x4)
            +WriteLmMetaAndManifest()
        }
        class ProxyBvhBuilder {
            <<NEW - P2>>
            -vector~Bvh4Node~ m_TlasNodes
            -vector~Bvh4Blas~ m_BlasList
            +ExtractProxyLodFromMini(miniPath, targetErr)
            +Build4WideSahBlas(mesh, splitBudget030)
            +BuildInstancedTlas(instances)
        }
        class IGpuRayTracer {
            <<IFACE - P2>>
            +QueryCaps() RayTracerCaps*
            +BuildAccelStructure(tlas, blasList, mipTails)* bool
            +ReleaseAccelStructure()* void
            +DispatchRayBatch(ctx, rayQueue, hitQueue)* void
        }
        class ComputeBvhRayTracer {
            <<NEW - P2>>
            -ComputePSO m_Trace4WideBvhPSO
            -uint32_t m_MaxMicroBatchMs = 150
            -uint32_t m_CurrentChunkRays = 32768
            -bool m_GpuCircuitBroken
            +QueryCaps() override
            +BuildAccelStructure(tlas, blasList, mipTails) override
            +ReleaseAccelStructure() override
            +DispatchRayBatch(ctx, rayQueue, hitQueue) override
        }
        class DxrRayQueryTracer {
            <<NEW - P3>>
            -ComputePSO m_InlineRayQueryPSO
            +QueryCaps() override
            +BuildAccelStructure(tlas, blasList, mipTails) override
            +ReleaseAccelStructure() override
            +DispatchRayBatch(ctx, rayQueue, hitQueue) override
        }
        class VirtualLightmapBaker {
            <<NEW - P2>>
            -IGpuRayTracer* m_RayTracer
            -ColorBuffer m_Fp32AccumBuffer
            -float m_ConvergenceVarianceEps
            +BakeFeedCacheBounces(ctx)
            +BakeMegaTextureTiles(ctx, charts)
            +DenoiseAndDilateCharts()
            +PruneFlatTilesToStaticMinMip()
            +ExportNyxVtAndManifest()
        }
        class PathTracedProbeBaker {
            <<NEW - P2>>
            -IGpuRayTracer* m_RayTracer
            +RelocateTrappedProbes()
            +BakeIrradianceSh9Grid(feedCache)
            +BakeChebyshevAndReflectionProbes_P3()
            +ExportProbeArchive(outPath)
        }
        class MitsubaValidator {
            <<KEEP>>
            +compare_images(image_a_path, image_b_path, mode)
        }
    }

    %% Inheritance / Interface Realizations
    IShaderBackend <|.. RuntimeSlangBackend
    IShaderBackend <|.. PrecompiledDxilBackend
    IDagCuller <|.. PersistentDagCuller
    IDagCuller <|.. BfsIndirectDagCuller
    IVisBufferRasterizer <|.. MeshShaderVisRasterizer
    IVisBufferRasterizer <|.. VertexPullingVisRasterizer
    IShadowBackend <|.. VsmShadowBackend
    IShadowBackend <|.. CsmShadowBackend
    IVtSystem <|.. FullHardwareVtSystem
    IVtSystem <|.. ToasterSoftwareVtSystem
    IGpuRayTracer <|.. ComputeBvhRayTracer
    IGpuRayTracer <|.. DxrRayQueryTracer

    %% Composition, Usage & Production
    SceneViewer --> GraphicsCore : Initialize()
    SceneViewer *-- LightingPolicy : manages mode
    SceneViewer --> SceneManifest : validates bake
    SceneViewer --> Renderer : renders frame
    SceneViewer --> VirtualLightmapSystem : Baked/Hybrid VLM
    SceneViewer --> ProbeVolumeSystem : dynamic SH probes
    NyxBakerCLI --> GraphicsCore : InitializeHeadless()
    NyxBakerCLI --> ModelConvert : cook-mesh (CPU)
    NyxBakerCLI --> VirtualLightmapBaker : bake-lighting
    NyxBakerCLI --> PathTracedProbeBaker : bake-probes
    GraphicsCore *-- DeviceCaps : probes GPU tier
    GraphicsCore *-- GpuMemory : D3D12MA pools
    GraphicsCore --> SimdPlatform : x64 / ARM64
    ProgramManager *-- IShaderBackend : runtime / DXIL
    ProgramManager --> ProgramBinder : reflection/RS
    Renderer --> ProgramManager : SM 6.2 / 6.6
    Renderer --> LightingPolicy : mode branches
    Renderer --> DynamicLocalLightArray : Hybrid CBV lights
    Renderer *-- IDagCuller : cull backend
    Renderer *-- IVisBufferRasterizer : vis rasterizer
    Renderer *-- IShadowBackend : shadow backend
    Renderer --> ObjectVelocityPass : resolve + velocity
    Renderer --> GeometryStreaming : VG chunks
    Renderer --> TextureStreaming : VT streaming
    Renderer --> Reconstruction : upscale/AA
    Reconstruction *-- SpatialUpscalerBackend : Compatibility tier
    TextureStreaming *-- IVtSystem : Full vs Toaster
    TextureStreaming --> NyxVtContainer : reads .nyxvt v2
    VirtualLightmapSystem --> NyxVtContainer : lockstep BC6H+BC7
    VirtualLightmapSystem --> TextureStreaming : registers VLM
    ProbeVolumeSystem *-- IrradianceProbeGrid : SH9 P2
    ProbeVolumeSystem *-- LocalReflectionProbeArray : IBL P3
    ObjectVelocityPass --> VirtualLightmapSystem : samples VLM
    ObjectVelocityPass --> ProbeVolumeSystem : samples probes
    ModelConvert --> MeshletBuilder : LOD + UV seams
    ModelConvert --> LightmapUvGenerator : dedicated LM UV
    VirtualLightmapBaker --> ProxyBvhBuilder : 4-wide BVH
    VirtualLightmapBaker --> IGpuRayTracer : ray batches
    VirtualLightmapBaker --> DirectXTexBcEncoder : D3D11/CPU BC
    VirtualLightmapBaker ..> NyxVtContainer : writes VLM .nyxvt
    VirtualLightmapBaker ..> SceneManifest : writes hashes
    PathTracedProbeBaker --> ProxyBvhBuilder : shares BVH
    PathTracedProbeBaker --> IGpuRayTracer : shares tracer
    VirtualLightmapBaker --> MitsubaValidator : MAE/SSIM check
    DirectXTexBcEncoder --> ProgressReporter : cook-vt / VLM progress
    VirtualLightmapBaker --> ProgressReporter : Stage 2/3 progress
    PathTracedProbeBaker --> ProgressReporter : probe bake progress
    NyxBakerCLI --> ProgressReporter : CLI progress

    %% Color Classes
    classDef newClass fill:#e8f5e9,stroke:#2e7d32,stroke-width:2px,color:#1b5e20
    classDef ifaceClass fill:#e3f2fd,stroke:#1565c0,stroke-width:2px,stroke-dasharray:5 5,color:#0d47a1
    classDef modClass fill:#fff3e0,stroke:#ef6c00,stroke-width:2px,color:#e65100
    classDef retClass fill:#f5f5f5,stroke:#616161,stroke-width:1px,color:#212121
    classDef remClass fill:#ffebee,stroke:#c62828,stroke-width:2px,stroke-dasharray:3 3,color:#b71c1c
    class SceneViewer modClass
    class NyxBakerCLI newClass
    class LegacyZlibDep remClass
    class GraphicsCore modClass
    class DeviceCaps newClass
    class SimdPlatform newClass
    class GpuMemory modClass
    class NyxVtContainer modClass
    class DirectXTexBcEncoder modClass
    class ProgressReporter newClass
    class IShaderBackend ifaceClass
    class RuntimeSlangBackend newClass
    class PrecompiledDxilBackend newClass
    class ProgramManager modClass
    class ProgramBinder modClass
    class LightingPolicy newClass
    class SceneManifest newClass
    class DynamicLocalLightArray newClass
    class Renderer modClass
    class IDagCuller ifaceClass
    class PersistentDagCuller retClass
    class BfsIndirectDagCuller newClass
    class IVisBufferRasterizer ifaceClass
    class MeshShaderVisRasterizer retClass
    class VertexPullingVisRasterizer newClass
    class ObjectVelocityPass modClass
    class IShadowBackend ifaceClass
    class VsmShadowBackend modClass
    class CsmShadowBackend newClass
    class Reconstruction modClass
    class SpatialUpscalerBackend newClass
    class GeometryStreaming modClass
    class TextureStreaming modClass
    class IVtSystem ifaceClass
    class FullHardwareVtSystem modClass
    class ToasterSoftwareVtSystem newClass
    class VirtualLightmapSystem newClass
    class ProbeVolumeSystem newClass
    class IrradianceProbeGrid newClass
    class LocalReflectionProbeArray newClass
    class ModelConvert modClass
    class MeshletBuilder modClass
    class LightmapUvGenerator newClass
    class ProxyBvhBuilder newClass
    class IGpuRayTracer ifaceClass
    class ComputeBvhRayTracer newClass
    class DxrRayQueryTracer newClass
    class VirtualLightmapBaker newClass
    class PathTracedProbeBaker newClass
    class MitsubaValidator retClass
```

### 1.3 运行时双档位渲染管线分流（Full SM 6.6 vs Compatibility SM 6.2）

```mermaid
flowchart TD
    Start["SceneViewer 启动与 DeviceCaps 探测"] --> TierCheck{"FeatureTier 判定"}
    TierCheck -->|"Full (SM 6.6 + MeshShader + Int64Atomic)"| FullShader["RuntimeSlangBackend / Slang+DXC"]
    TierCheck -->|"Compatibility (SM 6.2 / Adreno 8cx Gen 3)"| Sm62Shader["PrecompiledDxilBackend (Shaders_sm62.nyxshdr)"]

    FullShader --> FullCull["PersistentDagCuller (1-dispatch while loop)"]
    FullCull --> FullVis["MeshShaderVisRasterizer (64-bit atomic VisBuffer + ExportDepth)"]
    FullVis --> FullShadow["VsmShadowBackend (Virtual Shadow Map)"]
    FullShadow --> FullVt["FullHardwareVtSystem (HW Tiled + Sampler Feedback)"]
    FullVt --> FullRecon["Reconstruction (DLSS / TAA)"]

    Sm62Shader --> Sm62Cull["BfsIndirectDagCuller (BFS 多 Pass ExecuteIndirect)"]
    Sm62Cull --> Sm62Vis["VertexPullingVisRasterizer (VS 顶点拉取 R32_UINT + HW Early-Z)"]
    Sm62Vis --> HZB["GenerateHZB (Per-Mip SRV + Subresource 状态隔离)"]
    HZB --> Resolve["ResolveVBufferToGBuffer (32-bit 解包 + LM_UV -> g_GBufferLM R16G16_UNORM)"]
    Resolve --> Sm62Shadow["CsmShadowBackend (Hybrid: 动态投影体 / Fallback: 全场景)"]
    Sm62Shadow --> Sm62Vt["ToasterSoftwareVtSystem (32-slot BC6H+BC7 锁步池 + R16G16_UINT 页表 + 4x4 软件反馈)"]
    Sm62Vt --> Deferred["DeferredLighting (SW VT 页表漫步 + 256px Tail 回退 + SH9 探针)"]
    Deferred --> Sm62Recon["ReconstructionFallbackCS (TAA / SpatialUpscaler + 5-tap RCAS 锐化)"]
```

---

## 2. 资产处理、烘焙与启动渲染总览工作流

离线准备由无头控制台工具 `NyxBakerCLI.exe` 完成，运行时由 `SceneViewer.exe` 加载预构建产物并根据 `SceneManifest` 自动判定渲染模式：

```mermaid
flowchart TD
    RawGltf["原始场景资产 scene.gltf + 纹理"] --> CookShaders["x64: NyxBakerCLI cook-shaders"]
    RawGltf --> CookMesh["CPU 无头: NyxBakerCLI cook-mesh"]
    RawGltf --> CookVt["CPU 无头: NyxBakerCLI cook-vt"]

    CookShaders --> ShdrOut["Shaders_sm62.nyxshdr (16 个 SM 6.2 排列 + 序列化反射/根签名)"]
    CookMesh --> MiniOut["scene.mini (256 KiB VG Page DAG + Meshlet + Per-Vertex LM_UV / PSO_HAS_LM_UV)"]
    CookVt --> VtOut["scene.nyxvt (VT v2 纹理容器 + 4px 边界)"]

    RawGltf --> BakeLight["无头 GPU: NyxBakerCLI bake-lighting"]
    MiniOut -.->|"提供一致的 MiniAssetHash & 确定性 LM_UV"| BakeLight
    BakeLight --> VlmOut["scene.vlm.nyxvt + .vlm.lut.bin (v2 实例矩形 + 双层锁步 BC6H/BC7)"]
    BakeLight --> ManifestOut["scene.manifest.json (太阳参数 + VLM/Mini 哈希)"]

    RawGltf --> BakeProbes["无头 GPU: NyxBakerCLI bake-probes"]
    BakeProbes --> ProbeOut["scene.probes.bin (3D SH9 辐照度探针网格)"]
    BakeProbes --> ManifestOut

    ShdrOut --> Viewer["ARM64/x64: SceneViewer.exe"]
    MiniOut --> Viewer
    VtOut --> Viewer
    VlmOut --> Viewer
    ProbeOut --> Viewer
    ManifestOut --> Viewer

    Viewer --> PolicyCheck{"LightingPolicy::ResolveMode 校验"}
    PolicyCheck -->|"Manifest 存在且太阳方向/角直径/MiniHash 匹配"| ActiveMode["Baked 或 Hybrid 模式 (VLM + SH9 + CSM 动态投影体)"]
    PolicyCheck -->|"无 Manifest 或哈希/太阳参数失配"| FallbackMode["DynamicFallback 模式 (CSM + IBL + SSAO/XeGTAO)"]
```

> [!IMPORTANT]
> 建议按 **`cook-mesh` -> `bake-lighting` -> `bake-probes`** 的顺序执行：因为 `bake-lighting` 在写出 `.manifest.json` 时会计算同名 `.mini` 文件的快速哈希（`MiniAssetHash`）。若在尚未生成 `.mini` 前先烘焙，运行时 `SceneViewer` 加载到真实 `.mini` 时会检测到哈希不一致并触发回落。

---

## 3. 分阶段标准工作流与命令清单

### 3.1 工程构建（ARM64 与 x64）

在 Windows ARM64 开发机上统一使用 ARM64 版 MSBuild 进行构建：

1. **构建 ARM64 Release 全目标（运行引擎与机载无头烘焙用）**
   ```powershell
   & 'C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\MSBuild\Current\Bin\arm64\MSBuild.exe' C:\Nyx\Nyx.sln /t:Core,Model,SceneViewer,Tests,NyxBakerCLI /p:Configuration=Release /p:Platform=ARM64 /m /nr:false /v:minimal
   ```
   - 产物目录：[ARM64 Output](file:///C:/Nyx/MiniEngine/Build/ARM64/Release/Output)（`SceneViewer\SceneViewer.exe`、`NyxBakerCLI\NyxBakerCLI.exe`、`D3D12\D3D12Core.dll`）
   - ARM64 构建通过 `NYX_ENABLE_RUNTIME_SLANG=0;NYX_USE_PRECOMPILED_SHADERS=1` 完全隔离 `Slang` 与运行期 `DXC`，只加载离线预编译 `.nyxshdr`。

2. **构建 x64 Release 全目标（用于 `cook-shaders` 编译 Slang 着色器或 x64 对照运行）**
   ```powershell
   & 'C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\MSBuild\Current\Bin\arm64\MSBuild.exe' C:\Nyx\Nyx.sln /t:Core,Model,SceneViewer,Tests,NyxBakerCLI /p:Configuration=Release /p:Platform=Windows /nr:false /v:minimal
   ```
   > [!NOTE]
   > 在 ARM64 主机上编译 x64 目标时，请省略 `/m`（单线程构建），避免 x64 仿真进程并行 LTCG 链接产生内存争用。

---

### 3.2 Shader 离线预编译工作流（`cook-shaders`）

只要修改了 [CommonResources.slang](file:///C:/Nyx/MiniEngine/Model/Shaders/CommonResources.slang)、[BfsDagCull.slang](file:///C:/Nyx/MiniEngine/Model/Shaders/VirtualGeometry/BfsDagCull.slang)、[VBufferVS.slang](file:///C:/Nyx/MiniEngine/Model/Shaders/VirtualGeometry/VBufferVS.slang)、[ResolveVBufferToGBuffer.slang](file:///C:/Nyx/MiniEngine/Model/Shaders/VirtualGeometry/ResolveVBufferToGBuffer.slang)、[DeferredLighting.slang](file:///C:/Nyx/MiniEngine/Model/Shaders/Lighting/DeferredLighting.slang) 或 [Trace4WideBvh.slang](file:///C:/Nyx/MiniEngine/Model/Shaders/Baker/Trace4WideBvh.slang)，都需要通过 x64 `NyxBakerCLI` 重新生成 SM 6.2 着色器归档，并同步至 ARM64 运行目录：

```powershell
# 1. 使用 x64 NyxBakerCLI 离线编译全部 15 个 SM 6.2 Shader 排列（可加 --warp 走无头软光栅环境）
C:\Nyx\MiniEngine\Build\x64\Release\Output\NyxBakerCLI\NyxBakerCLI.exe cook-shaders `
  --output C:\Nyx\MiniEngine\Build\ARM64\Release\Output\SceneViewer\Shaders_sm62.nyxshdr `
  --warp

# 2. 同步一份到 ARM64 NyxBakerCLI 同级目录，供 bake-lighting / bake-probes 的 Compute BVH 使用
Copy-Item C:\Nyx\MiniEngine\Build\ARM64\Release\Output\SceneViewer\Shaders_sm62.nyxshdr `
          C:\Nyx\MiniEngine\Build\ARM64\Release\Output\NyxBakerCLI\Shaders_sm62.nyxshdr -Force
```

该归档共包含 15 个编译好的 DXIL + 序列化反射 + Unbounded Root Signature 条目：`InstanceCull (Pass 0 / Pass 1 / NoHZB)`、`BfsDagCull (BeginPass / AdvanceLevel / ExpandNodes / CullMeshlets / BuildDrawArgs)`、`VBufferVS (Opaque / AlphaTest)`、`ResolveVBufferToGBuffer 32bit`、`ObjectVelocity 32bit`、`Skybox`、`DeferredLighting SM62`、`Trace4WideBvh`。

---

### 3.3 几何体 Meshlet 与虚拟纹理流送烘焙工作流（`cook-mesh` & `cook-vt`）

`cook-mesh` 在纯 CPU 无头模式下执行，不创建任何 `ID3D12Device`；`cook-vt` 由 [NyxBakerCLI/Main.cpp](file:///C:/Nyx/MiniEngine/BakerCLI/Main.cpp#L194-L320) 与 [TextureConvert.cpp](file:///C:/Nyx/MiniEngine/Model/AssetBuild/TextureConvert.cpp) 驱动，具备 **GPU 分块压缩防 TDR + 熔断降级 + `TEX_COMPRESS_PARALLEL` 多线程回退** 以及基于 [ProgressReporter.h](file:///C:/Nyx/MiniEngine/Core/Util/ProgressReporter.h) 的双模实时进度条（交互终端 `\r` 原地刷新 + 重定向日志心跳 + ETA）：

```mermaid
flowchart LR
    InputGltf["scene.gltf"] --> Parse["glTF::GltfAsset 解析"]
    Parse --> MeshPath["cook-mesh (纯 CPU)"]
    Parse --> VtPath["cook-vt (分块防 TDR 编码)"]

    MeshPath --> BuildM["Renderer::BuildModel (Meshlet DAG + LOD 简化 + LM UV 锁缝)"]
    BuildM --> PackM["Renderer::FinalizeGeometryPacking (256 KiB VG Page 对齐)"]
    PackM --> SaveM["Renderer::SaveModel -> scene.mini"]
    SaveM --> Classify["ClassifyLightmapVsProbeInstances + PruneFineLods"]

    VtPath --> FastPath{"已为完整 Mip BC6H/BC7 DDS?"}
    FastPath -->|"是"| FastRepack["零转码 Fast-Repack -> .nyxvt"]
    FastPath -->|"否"| ModeSel{"EncoderMode = auto / gpu / cpu"}
    ModeSel -->|"gpu / auto"| GpuChunk["D3D11 分块压缩 (512x512 Tile + Flush)"]
    GpuChunk -->|"发生 0x887A0005 TDR"| RetryBreak["Reset D3D11: 首次减半至 256x256, 再次触发熔断"]
    RetryBreak --> CpuPar["TEX_COMPRESS_PARALLEL + BC7_QUICK 多线程 CPU 编码"]
    ModeSel -->|"cpu (SceneViewer 运行期强制)"| CpuPar
    FastRepack --> NyxVtOut["scene.nyxvt (VT v2) + 像素加权进度与吞吐摘要"]
    GpuChunk -->|"成功"| NyxVtOut
    CpuPar --> NyxVtOut
```

**执行命令（ARM64 / x64 均可直接运行）：**

```powershell
# 1. 仅烘焙几何体（纯 CPU，固定 256 KiB 页大小，已存在时需加 --force 覆盖）
C:\Nyx\MiniEngine\Build\ARM64\Release\Output\NyxBakerCLI\NyxBakerCLI.exe cook-mesh `
  --input C:\Nyx\MiniEngine\SceneViewer\Assets\bistro-metalrough\bistro_metalrough.gltf `
  --force

# 2. 打包场景材质纹理到 .nyxvt（512x512 GPU 分块防 TDR + fast BC7 + 多线程 CPU 安全回退）
C:\Nyx\MiniEngine\Build\ARM64\Release\Output\NyxBakerCLI\NyxBakerCLI.exe cook-vt `
  --input C:\Nyx\MiniEngine\SceneViewer\Assets\bistro-metalrough\bistro_metalrough.gltf `
  --encoder auto --bc-quality fast --gpu-chunk 512 --force
```

> [!NOTE]
> `SceneViewer.exe` 在启动期通过 `SetTextureCompressPolicy(CpuOnly, Fast)` 强制运行期按需纹理转换走多线程 CPU，避免 D3D11 编码器触发 TDR 连带重置主 D3D12 渲染设备。

---

### 3.4 光照贴图（VLM）与探针（SH9）无头烘焙工作流（`bake-lighting` & `bake-probes`）

由 `Graphics::InitializeHeadless()` 初始化无窗口 D3D12 设备与 `DeviceCaps`（无视窗交换链、`Display`、`ImGui`、`TemporalEffects`），在真实 GPU 上通过 SM 6.2 Compute 4-wide BVH 路径追踪完成离线烘焙（可选 `--warp` 进行纯软件适配器校验，或 `--probe-only` 仅检查硬件能力）：

- **无孔洞全量光栅化与软件虚拟纹理流送（Route A + B）**：
  - [ProxyBvhBuilder.cpp](file:///C:/Nyx/MiniEngine/Model/Baker/ProxyBvhBuilder.cpp) 遍历严格对齐 `ModelConvert::WalkGraph` 的 DFS 节点索引：为每个唯一 `cgltf_mesh` 调用 `GenerateMeshPrimitivesLmUv` 生成不重叠局部 `LM_UV`（同步写入 `.mini` 顶点流并标记 `PSOFlags::kHasLmUv`），再按世界空间表面积生成 `v2 .vlm.lut.bin`（`VlmInstanceTransform`）；光栅阶段覆盖全量场景三角面（无跳面抽稀），4-wide BVH 光追代理则按**面积降序**保留最大 40 万核心结构面（避免墙面/建筑主立面出现孔洞与零值黑块）。
  - [VirtualLightmapBaker.cpp](file:///C:/Nyx/MiniEngine/Model/Baker/VirtualLightmapBaker.cpp) 将未击中默认 `StaticSunVis` 置为 `1.0`、执行 `12` 轮 Ping-Pong Gutter 膨胀、用均值辐照度填充背景与缝隙，并衰减离线反照率饱和度以抑制室内/霓虹染色渗透。
  - [ToasterSoftwareVtSystem.cpp](file:///C:/Nyx/MiniEngine/Model/VirtualTexture/ToasterSoftwareVtSystem.cpp) 分配 `32` 槽位（`8x4`、`256x256`、`4.00 MiB`）双层锁步物理池（`BC6H_UF16` + `BC7_UNORM`）与 `R16G16_UINT` 多级页表；[ResolveVBufferToGBuffer.slang](file:///C:/Nyx/MiniEngine/Model/Shaders/VirtualGeometry/ResolveVBufferToGBuffer.slang) 插值 `LM_UV` 并输出图集 UV 至 `g_GBufferLM`（`R16G16_UNORM`）；[DeferredLighting.slang](file:///C:/Nyx/MiniEngine/Model/Shaders/Lighting/DeferredLighting.slang) 每 `4x4` 像素通过 `UAV_SW_VT_FEEDBACK` 提交请求并按页表采样物理池（未命中或远距回退至 `256px` 常驻尾部 `SRV_VLM_LAYER0/1`）；[SceneViewer/Main.cpp](file:///C:/Nyx/MiniEngine/SceneViewer/Main.cpp) 在光照 Pass 后执行 `ResolveSceneFeedbackCapture` 驱动 LRU 换入换出。

```mermaid
flowchart LR
    Init["InitializeHeadless() -> ProbeDeviceCaps() (Tier = Baker)"] --> Proxy["ProxyBvhBuilder::ExtractProxyLodFromGltf() + 生成非重叠 LM UV"]
    Proxy --> Sah["ProxyBvhBuilder::Build4WideSahBlas() (4-wide SAH BVH)"]
    Sah --> TraceSetup["ComputeBvhRayTracer::BuildAccelStructure() (固定 <=64K 光线 GPU 窗口)"]

    TraceSetup --> LightPipe["bake-lighting (VirtualLightmapBaker)"]
    LightPipe --> L1["Stage 1: BakeFeedCacheBounces (直接太阳光 + 多反弹辐照度缓存)"]
    L1 --> L2["Stage 2: BakeMegaTextureTiles (流式纹素块 + 逐批 Flush(true) + 150ms 自适应限流)"]
    L2 --> L3["Stage 3: DenoiseAndDilateCharts (OpenMP 并行双边滤波 + Ping-Pong 4px 膨胀)"]
    L3 --> L4["Stage 4: 零拷贝 DirectXTex BC6H/BC7 编码 -> scene.vlm.nyxvt + scene.manifest.json"]

    TraceSetup --> ProbePipe["bake-probes (PathTracedProbeBaker)"]
    ProbePipe --> P1["RelocateTrappedProbes (重定位几何体内部探针)"]
    P1 --> P2["BakeIrradianceSh9Grid (分块流式追踪 + 9 系数 SH9 + ProgressReporter)"]
    P2 --> P3["ExportProbeArchive -> scene.probes.bin + 更新 scene.manifest.json"]
```

**常用命令示例（以 Bistro 场景为例，已在 Snapdragon 8cx Gen 3 ARM64 真机验证）：**

```powershell
# 1. 仅检测无头 D3D12 设备能力（不读写资产）
C:\Nyx\MiniEngine\Build\ARM64\Release\Output\NyxBakerCLI\NyxBakerCLI.exe bake-lighting --probe-only

# 2. 运行真机 ARM64 GPU Compute VLM 光照烘焙，并执行运行时清单自检 (--verify-runtime)
C:\Nyx\MiniEngine\Build\ARM64\Release\Output\NyxBakerCLI\NyxBakerCLI.exe bake-lighting `
  --input C:\Nyx\MiniEngine\SceneViewer\Assets\bistro-metalrough\bistro_metalrough.gltf `
  --atlas-res 2048 --spp 16 --max-proxy-tris 400000 `
  --verify-runtime

# 3. 运行真机 ARM64 GPU Compute SH9 动态物体探针烘焙（多实例大场景需保持相同 --atlas-res 以便实例图集打包通过）
C:\Nyx\MiniEngine\Build\ARM64\Release\Output\NyxBakerCLI\NyxBakerCLI.exe bake-probes `
  --input C:\Nyx\MiniEngine\SceneViewer\Assets\bistro-metalrough\bistro_metalrough.gltf `
  --atlas-res 2048 --probe-grid 8 --spp 32 `
  --verify-runtime
```

**关键 CLI 参数参考（定义于 [NyxBakerCLI/Main.cpp](file:///C:/Nyx/MiniEngine/BakerCLI/Main.cpp#L69-L137)）：**

| 参数 | 默认值 | 适用命令 | 说明 |
| :--- | :--- | :--- | :--- |
| `--input <path>` / `-i` | 必填（`--probe-only` 除外） | 资产类全部 | 输入 `.gltf` 场景路径 |
| `--output <path>` / `-o` | 按输入自动派生后缀 | 全部 | 指定 `.mini` / `.nyxvt` / `.nyxshdr` / `.vlm.nyxvt` / `.probes.bin` |
| `--atlas-res <N>` | `512` | `bake-lighting`, `bake-probes` | 光照贴图图集逻辑分辨率 / 代理几何光照分辨率 |
| `--spp <N>` | `8` (`bake-probes` 最低钳制为 `16`) | `bake-lighting`, `bake-probes` | 每纹素 / 每探针路径追踪采样数 |
| `--bounces <N>` | `2` | `bake-lighting` | Feed Cache 多反弹次数 |
| `--probe-grid <N>` | `8` (`8 x 4 x 8 = 256` 探针) | `bake-probes` | SH9 探针三维网格分辨率 `[N, max(2, N/2), N]` |
| `--max-proxy-tris <N>` | `400000` | `bake-lighting`, `bake-probes` | 代理 BVH 三角面面积优先截断上限 |
| `--sun-azimuth / --sun-elevation / --sun-diameter` | `30` / `55` / `0.533` | `bake-lighting`, `bake-probes` | 烘焙输入太阳方位角、仰角与角直径（写入清单作为运行时校验基准） |
| `--probe-only` / `--warp` | `false` | 全部 GPU 命令 | 仅探测 D3D12 能力 / 强制使用 WARP 软件适配器 |
| `--verify-runtime` | `false` | `bake-lighting`, `bake-probes` | 烘焙结束后回读 `.vlm.nyxvt` / `.probes.bin` 与 `.manifest.json` 校验切换逻辑 |
| `--encoder <mode>` | `auto` | `cook-vt` | 纹理编码器选择：`auto`（分块 GPU + 熔断转并行 CPU）、`gpu`、`cpu` |
| `--bc-quality <tier>` | `fast` | `cook-vt`, `bake-lighting` | BC7 压缩质量档位：`fast`（`BC7_QUICK`）、`default`、`high` |
| `--gpu-chunk <N>` | `512` | `cook-vt` | GPU 分块压缩最大切片边长（钳制在 `128..1024`，4 对齐） |
| `--force` | `false` | `cook-mesh`, `cook-vt` | 强制覆盖已存在的构建产物 |

---

### 3.5 启动渲染与运行时切换工作流（`SceneViewer.exe`）

`SceneViewer.exe` 在 [SceneViewer/Main.cpp](file:///C:/Nyx/MiniEngine/SceneViewer/Main.cpp#L625-L665) 支持以下命令行参数，可在正式渲染模式或自动化回归冒烟模式下启动：

```mermaid
sequenceDiagram
    participant CLI as 启动参数 (-model / -lightingMode / -prebuiltOnly)
    participant App as SceneViewer
    participant Core as GraphicsCore + DeviceCaps + ProgramManager
    participant Man as SceneManifest + VLM + Probes
    participant Ren as Renderer (SM 6.2 Compatibility / SM 6.6 Full)

    CLI->>App: 解析 -model / -instances / -lightingMode / -smokeFrames
    App->>Core: Graphics::Initialize() -> 探测 DeviceCaps
    Core->>Core: ARM64 加载 PrecompiledDxilBackend(Shaders_sm62.nyxshdr)
    App->>Ren: Renderer::Initialize() -> 按 DeviceCaps 构建 culling/vis/shadow PSO
    App->>Man: LoadModel() + 读取 .manifest.json / .vlm.nyxvt / .probes.bin
    App->>Man: ApplyLightingPolicy() 校验太阳方向与 MiniAssetHash
    Man-->>Ren: 匹配则启用 Baked/Hybrid；失配或缺失则自动降级 DynamicFallback
    loop 每帧渲染 (直至退出或达到 -smokeFrames)
        App->>Ren: RenderVisibility -> ResolveVBufferToGBuffer -> Shadows -> XeGTAO -> DeferredLighting -> Reconstruction
    end
```

**常用启动命令示例：**

```powershell
# 1. ARM64 真机启动并渲染 5 帧自动化冒烟测试（已验证 Bunny 场景：exit=0, avgMs=135.51 @ 2560x1600）
C:\Nyx\MiniEngine\Build\ARM64\Release\Output\SceneViewer\SceneViewer.exe `
  -model C:\Nyx\MiniEngine\SceneViewer\Assets\bunny\bunny.gltf `
  -instances 1 -smokeFrames 5 -lightingMode Hybrid

# 2. 使用已 cook 好的 .mini + 已烘焙 VLM/Probes 启动交互式浏览（禁止运行期临时重新 cook）
C:\Nyx\MiniEngine\Build\ARM64\Release\Output\SceneViewer\SceneViewer.exe `
  -model C:\Nyx\MiniEngine\SceneViewer\Assets\bistro-metalrough\bistro_metalrough.gltf `
  -instances 1 -prebuiltOnly 1 -lightingMode Hybrid

# 3. 运行 10 帧后自动导出 D3D12MA 显存/UMA 快照 JSON
C:\Nyx\MiniEngine\Build\ARM64\Release\Output\SceneViewer\SceneViewer.exe `
  -model C:\Nyx\MiniEngine\SceneViewer\Assets\bistro-metalrough\bistro_metalrough.gltf `
  -instances 1 -dumpGpuMem C:\Nyx\docs\bistro_gpumem.json

# 4. Bistro 完整 Toaster 闭环基准（Hybrid + SW VT + 512 纹理封顶 + 0.45 空间升采样，Adreno 8cx Gen 3 已实测）
C:\Nyx\MiniEngine\Build\ARM64\Release\Output\SceneViewer\SceneViewer.exe `
  -model C:\Nyx\MiniEngine\SceneViewer\Assets\bistro-metalrough\bistro_metalrough.gltf `
  -instances 1 -prebuiltOnly 1 -lightingMode Hybrid -smokeFrames 60
```

**`SceneViewer.exe` 参数与 Debug UI 面板速查：**

| 参数 / 调试入口 | 说明 |
| :--- | :--- |
| `-model <path>` | 加载指定的 `.gltf` 场景（默认 `Assets/bunny/bunny.gltf`） |
| `-instances <N>` | 场景实例化数量（`1..1000000`） |
| `-lightingMode <Baked\|Hybrid\|DynamicFallback>` | 请求运行时光照模式；若清单或烘焙产物校验失败会自动降级并在控制台输出 `reason=...` |
| `-prebuiltOnly <0\|1>` | 设为 `1` 时只加载已生成的 `.mini`，禁用启动期自动重编 |
| `-rebuild <0\|1>` | 强制重建模型缓存（`-prebuiltOnly 1` 会优先禁止重建） |
| `-renderScale <0.25..1.0>` | 覆盖 Compatibility 档空间渲染缩放（默认 `0.45`，配合 `ReconstructionFallbackCS` 空间升采样与 RCAS 锐化输出至原生窗口） |
| `-smokeFrames <N>` | 渲染指定帧数后打印 `[SceneViewer Smoke]` 统计摘要并干净退出 |
| `-dumpGpuMem <path>` | 延迟 10 帧后导出 D3D12MA 内存分布 JSON（可用 `GpuMemDumpVis.py` 可视化） |
| `-textureMaxSize <N>` | 手动限制纹理最大边长（未指定且无硬件 VT 的 Compatibility/UMA 档位按用途分级：`BaseColor/Normal = 1024`，辅助贴图 `= 512`） |

**运行时 Debug UI 入口（`Backspace` 打开 `Engine Tuning` 菜单）：**

| 菜单路径 | 功能 |
| :--- | :--- |
| `Visualize/View Mode` | `0..9`：几何/VSM 调试；`10: CSMShadow`、`11: VLM_Irradiance`、`12: VLM_StaticSunVis`、`13: SH9_Probes`、`14: VLM_PageTable`（共 15 种视图） |
| `Visualize/Show SH9 Probe Spheres` | 在画面中开启/关闭 3D SH9 光照探针球体深度测试叠加显示（按 `EvaluateSh9` 着色） |
| `Viewer/Lighting/Lighting Mode` | 动态切换 `Baked` / `Hybrid` / `DynamicFallback` |
| `Viewer/Lighting/Sync Sun To Manifest` | 将滑块太阳方位角/仰角/角直径一键同步回已烘焙的 `.manifest.json` 基准 |
| `Graphics/Toaster Render Scale` | 实时调整渲染分辨率比例（默认 `0.45`，低配目标不超过 `720p` 高度后由 `SpatialUpscalerBackend` + RCAS 锐化输出） |

**Snapdragon 8cx Gen 3 (`Adreno 8cx Gen 3`, SM 6.2 UMA) 最新实测数据（Route A+B 完成后，Bistro `4.2M` 原三角面 / `2048x2048` SW VT VLM `cov=73.2%`, `863,460` 占用纹素 / `573` 纹理）：**
- `Hybrid` 模式（`1152x720 -> 2560x1600`，60 帧均值）：`avgMs = 71.02 ms`，`D3D12MA BlockBytes = 1227.12 MiB`（`AllocationBytes = 947.30 MiB`，包含 `BaseColor/Normal 1024px` 升级与 `4.00 MiB` 32 槽位 SW VT 物理池，稳定低于 `1.5 GiB` 上限）。
- `Baked` 模式（`1152x720 -> 2560x1600`，60 帧均值）：`avgMs = 41.41 ms`（跳过 CSM 深度渲染）。
- `Bunny` 无烘焙资产回退验证（`bunny.gltf -lightingMode Hybrid -smokeFrames 10`）：自动切换至 `effective=DynamicFallback`，`avgMs = 70.94 ms`，`exit=0`。

---

### 3.6 UML 与代码双向同步工作流（`Scripts/uml_sync.py`）

每次重构架构、增删类或变更关键常量（如 `.mini` `kPageSizeInBytes = 256 KiB`、`Shaders_sm62.nyxshdr`、SM 6.2/6.6 禁用边界等）后，运行双向审校脚本验证架构一致性：

```powershell
# 执行 render -> extract -> verify -> derive 完整双向工作流（当前阶段为 P2）
python C:\Nyx\Scripts\uml_sync.py workflow --phase P2

# 仅执行门禁校验（CI 模式下任意不变量或节点缺失即返回非零退出码）
python C:\Nyx\Scripts\uml_sync.py verify --phase P2
```

审校结果写入 [UmlCodeAuditReport.md](file:///C:/Nyx/docs/UmlCodeAuditReport.md) 与 [extracted_code_uml.json](file:///C:/Nyx/docs/extracted_code_uml.json)。
