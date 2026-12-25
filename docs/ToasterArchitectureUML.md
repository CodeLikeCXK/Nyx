# Nyx Toaster Architecture Specification

> **Version**: `2.0.0` · **Engine**: Nyx (DirectX 12 / MiniEngine) · **Spec**: [toaster_architecture_spec.json](file:///C:/Nyx/docs/toaster_architecture_spec.json)

## 1. Color & Marker Legend

| Marker | Status | Visual Color | Meaning |
| :--- | :--- | :--- | :--- |
| `<<NEW - Px>>` | `new` | `#e8f5e9` | New class, subsystem, or CLI module to implement |
| `<<IFACE - Px>>` | `interface` | `#e3f2fd` | New abstraction interface decoupling Full vs Toaster backends |
| `<<MOD - Px>>` | `modified` | `#fff3e0` | Existing Nyx file/module requiring targeted refactoring |
| `<<KEEP>>` | `retained` | `#f5f5f5` | Existing Nyx module retained intact (e.g. Full SM 6.6 tier or validation tools) |
| `<<REMOVE - Px>>` | `removed` | `#ffebee` | Legacy dead dependency or SM 6.2-incompatible item to remove |

## 2. Target Architecture UML Diagram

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
        class DualCurveLodConfig {
            <<NEW - P2>>
            +float LodErrorNear
            +float LodErrorFar
            +float LodDistNear
            +float LodDistFar
            +float NearAdaptiveWeight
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
            -GpuResource m_VlmPhysPool0
            -GpuResource m_VlmPhysPool1
            -GpuResource m_VlmPageTable
            -SoftwareFeedbackReadback m_Feedback
            +BeginFeedbackCapture(ctx) override
            +ResolveFeedbackAndStream(ctx) override
            +AttachVlmContainer(container) bool
            +MapLockstepTilePair(pairId, mip, tileIdx) override
        }
        class HlodRuntimeManager {
            <<NEW - P2>>
            +LoadForModel(model) bool
            +Update(ctx, cameraPos)
            +LookupDrawMeta(flatDrawIdx, clusterId, isProxy) bool
            +Shutdown()
        }
    }

    namespace Model_BakedGI_Runtime {
        class VirtualLightmapSystem {
            <<NEW - P2>>
            -shared_ptr~NyxVtContainer~ m_VlmContainer
            -TextureRef m_VlmLayer0Tex
            -TextureRef m_VlmLayer1Tex
            -StructuredBuffer m_VlmInstanceLutBuffer
            -uint32_t m_InstanceCount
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
            +GenerateMeshPrimitivesLmUv(inputs, outputs, grid) bool
            +PackInstanceRectsToAtlas(areas, atlasRes, gutter, outXforms) bool
            +GenerateNonOverlappingLmUv(meshData) bool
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
        class StaticMeshBatcher {
            <<NEW - P2>>
            +RunStaticSpatialBatching(modelData, asset, requests, ...)
            +PreSimplifyPrimitive(vb, ib, ...)
            +AppendRootLeafGraphNode(graph, translation)
        }
        class HlodBuilder {
            <<NEW - P2>>
            +BuildAndAppendSpatialHlod(modelData, dynamicNodes, streamCtx, cookOpts, outStats)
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
    BfsIndirectDagCuller --> DualCurveLodConfig : dual LOD curve
    SceneViewer --> HlodRuntimeManager : Update(cameraPos)
    HlodRuntimeManager --> Renderer : SRV_HLOD_CLUSTER_STATE_BUFFER
    NyxBakerCLI --> StaticMeshBatcher : cook-mesh --batch-cell
    NyxBakerCLI --> HlodBuilder : cook-mesh --build-hlod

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
    class DualCurveLodConfig newClass
    class StaticMeshBatcher newClass
    class HlodBuilder newClass
    class HlodRuntimeManager newClass
```

## 3. Forbidden Architectural Boundaries (Enforced by `verify`)

| Source | Forbidden Target | Rule / Rationale |
| :--- | :--- | :--- |
| `NyxBakerCLI` | `SceneViewer` | no window/UI loop |
| `ModelConvert` | `GraphicsCore` | cook-mesh is pure CPU |
| `ProgramBinder` | `RuntimeSlangBackend` | no slang.h in binder |
| `ToasterSoftwareVtSystem` | `FullHardwareVtSystem` | no HW Feedback or TiledResources |
| `VertexPullingVisRasterizer` | `MeshShaderVisRasterizer` | no MeshShader/64b atomic/ExportDepth |

## 4. Phased Implementation Manifest (P0 -> P3)

### Phase P0

| Node | Status | Target Files | Key Notes |
| :--- | :--- | :--- | :--- |
| `SceneViewer` | `modified` | `MiniEngine/SceneViewer/Main.cpp` | Add -prebuiltOnly and -lightingMode CLI/UI switches; verify SceneManifest against sun/asset hashes. |
| `NyxBakerCLI` | `new` | `MiniEngine/BakerCLI/Main.cpp` | Standalone console executable (/SUBSYSTEM:CONSOLE) for x64 & ARM64; cook-mesh creates zero D3D12 device; GPU bake uses InitializeHeadless(). |
| `LegacyZlibDep` | `removed` | `MiniEngine/SceneViewer/packages.config`, `MiniEngine/SceneViewer/SceneViewer.vcxproj`, `MiniEngine/Tests/Tests.vcxproj` | FileUtility.cpp commented out zlib.h long ago in favor of lz4. Remove dead NuGet/lib references instead of porting zlib to ARM64. |
| `GraphicsCore` | `modified` | `MiniEngine/Core/RHI/GraphicsCore.h`, `MiniEngine/Core/RHI/GraphicsCore.cpp` | Split InitializeHeadless() from Display, TemporalEffects, PostEffects, SSAO, XeGTAO, ParticleEffectManager, GameInput, and ImGuiManager. |
| `DeviceCaps` | `new` | `MiniEngine/Core/RHI/DeviceCaps.h`, `MiniEngine/Core/RHI/DeviceCaps.cpp` | Unified GPU capability tiering {Full, Compatibility, Baker}; detects UMA via D3D12_FEATURE_ARCHITECTURE + IDXGIAdapter3::QueryVideoMemoryInfo. |
| `SimdPlatform` | `new` | `MiniEngine/Core/Math/SimdPlatform.h` | DirectXMath baseline for vector math + minimal portable primitives for x64 SSE/F16C and ARM64 NEON/<bit>. |
| `IShaderBackend` | `interface` | `MiniEngine/Core/ShaderCompiler/IShaderBackend.h` | Separates runtime Slang+DXC compilation from offline precompiled DXIL + serialized reflection loading. |
| `RuntimeSlangBackend` | `new` | `MiniEngine/Core/ShaderCompiler/RuntimeSlangBackend.h`, `MiniEngine/Core/ShaderCompiler/RuntimeSlangBackend.cpp` | Extracted from ProgramManager::BuildProgram; used on dev machines and offline shader cooking. |
| `PrecompiledDxilBackend` | `new` | `MiniEngine/Core/ShaderCompiler/PrecompiledDxilBackend.h`, `MiniEngine/Core/ShaderCompiler/PrecompiledDxilBackend.cpp` | Loads offline SM 6.2 DXIL + serialized ProgramReflection + RootSignature + permutation manifest; zero Slang/DXC runtime dependency on ARM64. |
| `ProgramManager` | `modified` | `MiniEngine/Core/ShaderCompiler/ProgramManager.h`, `MiniEngine/Core/ShaderCompiler/ProgramManager.cpp`, `MiniEngine/Core/ShaderCompiler/ProgramDesc.h` | Supports sm_6_2 profile, Unbounded Descriptor Tables (bypassing 32-slot DynamicDescriptorHeap bitmap), and permutation manifest validation. |
| `ProgramBinder` | `modified` | `MiniEngine/Core/ShaderCompiler/ProgramBinder.h`, `MiniEngine/Core/ShaderCompiler/ProgramBinder.cpp`, `MiniEngine/Core/ShaderCompiler/ProgramReflection.h` | Decouple ProgramBinder.cpp from slang.h by introducing engine-owned ProgramScalarType; add reflection binary serialization. |
| `LightingPolicy` | `new` | `MiniEngine/Model/Scene/LightingPolicy.h`, `MiniEngine/Model/Scene/LightingPolicy.cpp` | LightingMode { Baked, Hybrid (default), DynamicFallback }; switches shader permutations/PSOs and handles automatic fallback on stale/missing bakes. |
| `SceneManifest` | `new` | `MiniEngine/Model/Scene/SceneManifest.h`, `MiniEngine/Model/Scene/SceneManifest.cpp` | Locks sun direction, angular diameter, color, and sun-to-sky ratio as bake inputs; mismatch triggers DynamicFallback or re-bake prompt. |

### Phase P1

| Node | Status | Target Files | Key Notes |
| :--- | :--- | :--- | :--- |
| `GpuMemory` | `modified` | `MiniEngine/Core/RHI/GpuMemory.h`, `MiniEngine/Core/RHI/GpuMemory.cpp` | Add VLM & probe memory pools and enforce UMA budget caps (<= 1.2-1.5 GiB total, VLM 32-48 MiB, staging 2-4 MiB). |
| `DynamicLocalLightArray` | `new` | `MiniEngine/Model/Scene/DynamicLocalLightArray.h`, `MiniEngine/Model/Scene/DynamicLocalLightArray.cpp` | Zero-shadow weapon/VFX dynamic point lights in Hybrid mode via small CBV array; replaces heavy 4K FillLightGrid pass. |
| `Renderer` | `modified` | `MiniEngine/Model/Scene/Renderer.h`, `MiniEngine/Model/Scene/Renderer.cpp` | Selects Full vs Compatibility backends via DeviceCaps; updates GeometryCommon.slang to 32-bit triangle unpacking. |
| `IDagCuller` | `interface` | `MiniEngine/Model/VirtualGeometry/IDagCuller.h` | Decouples SM 6.6 persistent thread DAG culling from SM 6.2 BFS indirect culling. |
| `BfsIndirectDagCuller` | `new` | `MiniEngine/Model/VirtualGeometry/BfsIndirectDagCuller.h`, `MiniEngine/Model/VirtualGeometry/BfsIndirectDagCuller.cpp`, `MiniEngine/Model/Shaders/VirtualGeometry/BfsDagCull.slang` | Multi-pass BFS ExecuteIndirect culler (zero while(true) deadlock on Adreno 690); passes buffer caps via CBV (no extra shader permutation). |
| `IVisBufferRasterizer` | `interface` | `MiniEngine/Model/Scene/IVisBufferRasterizer.h` | Abstracts Mesh Shader 64-bit atomic VisBuffer vs SM 6.2 VS Vertex Pulling R32_UINT + HW Depth. |
| `VertexPullingVisRasterizer` | `new` | `MiniEngine/Model/Scene/VertexPullingVisRasterizer.h`, `MiniEngine/Model/Scene/VertexPullingVisRasterizer.cpp`, `MiniEngine/Model/Shaders/VirtualGeometry/VBufferVS.slang` | SM 6.2 DrawInstanced Indirect VS vertex pulling COMPRESSED1 -> R32_UINT RTV + HW D32_FLOAT Early-Z (splits alpha-test queue; deletes ExportDepth). |
| `ObjectVelocityPass` | `modified` | `MiniEngine/Model/Shaders/VirtualGeometry/ObjectVelocity.slang`, `MiniEngine/Model/Shaders/VirtualGeometry/ResolveVBufferToGBuffer.slang` | Downstream adaptation: read R32_UINT VisBuffer + D32_FLOAT depth in SM 6.2; integrate VLM + SH Probe indirect fusion zero-GBuffer-bloat. |
| `IShadowBackend` | `interface` | `MiniEngine/Model/VSM/IShadowBackend.h` | Unified shadow interface backing shader-side IShadowSampler abstraction. |
| `VsmShadowBackend` | `modified` | `MiniEngine/Model/VSM/VirtualShadowMap.h`, `MiniEngine/Model/VSM/VirtualShadowMap.cpp`, `MiniEngine/Model/Shaders/VSM/VsmDAGCull.slang` | Retained ONLY for Full SM 6.6 tier; VsmDAGCull.slang is NOT ported to BFS/SM 6.2. |
| `CsmShadowBackend` | `new` | `MiniEngine/Model/VSM/CsmShadowBackend.h`, `MiniEngine/Model/VSM/CsmShadowBackend.cpp` | Hybrid mode renders dynamic casters only into 1-2 1024^2 cascades (composed via min(VLM_StaticSunVis, CSM_DynamicVis)); DynamicFallback renders full scene. |
| `Reconstruction` | `modified` | `MiniEngine/Core/PostProcess/Reconstruction.h`, `MiniEngine/Core/PostProcess/Reconstruction.cpp` | Select upscaler strictly by DeviceCaps (DLSS only when NGX supported, else TAA or SpatialUpscalerBackend); no arch-based feature split. |
| `SpatialUpscalerBackend` | `new` | `MiniEngine/Core/PostProcess/SpatialUpscalerBackend.h`, `MiniEngine/Core/PostProcess/SpatialUpscalerBackend.cpp` | 60fps Toaster spatial upscaler (FSR 1 EASU+RCAS / lightweight sharpen) for 540p-720p dynamic scaling; GSR deferred to P3. |
| `GeometryStreaming` | `modified` | `MiniEngine/Model/VirtualGeometry/GeometryStreaming.h`, `MiniEngine/Model/VirtualGeometry/GeometryStreaming.cpp`, `MiniEngine/Model/Scene/Model.h` | Keep .mini kPageSizeInBytes = 256 KiB invariant; shrink kChunkSizeInBytes to 8-16 MiB (32/64 pages) and cap uploads to 4-8 pages/frame on UMA. |
| `TextureStreaming` | `modified` | `MiniEngine/Model/VirtualTexture/TextureStreaming.h`, `MiniEngine/Model/VirtualTexture/TextureStreaming.cpp` | Routes strictly to either FullHardwareVtSystem or ToasterSoftwareVtSystem (never HW Tiled + SW Feedback); shrinks staging ring to 2-4 MiB on UMA. |
| `IVtSystem` | `interface` | `MiniEngine/Model/VirtualTexture/IVtSystem.h` | Unifies VT feedback + residency into two clean backends; pairs with shader-side IVirtualTextureSampler. |
| `FullHardwareVtSystem` | `modified` | `MiniEngine/Model/VirtualTexture/SparseTexture.h`, `MiniEngine/Model/VirtualTexture/TextureFeedback.h` | Full tier (SM 6.5+ Sampler Feedback + Tiled Resources Tier 2) only. |
| `ToasterSoftwareVtSystem` | `new` | `MiniEngine/Model/VirtualTexture/ToasterSoftwareVtSystem.h`, `MiniEngine/Model/VirtualTexture/ToasterSoftwareVtSystem.cpp` | SM 6.2 mandatory path: 32-slot (8x4) lockstep BC6H+BC7 physical pools, R16G16_UINT mipmapped Software Page Table, and 4x4 InterlockedOr GPU feedback readback (zero UpdateTileMappings / SamplerFeedback). |

### Phase P2

| Node | Status | Target Files | Key Notes |
| :--- | :--- | :--- | :--- |
| `NyxVtContainer` | `modified` | `MiniEngine/Core/RHI/NyxVtContainer.h`, `MiniEngine/Core/RHI/NyxVtContainer.cpp` | Extend .nyxvt v2 with 4px BC-aligned SVT borders, static MinMip table, lockstep BC6H+BC7 VLM pairs, and lighting metadata. |
| `DirectXTexBcEncoder` | `modified` | `MiniEngine/Model/AssetBuild/TextureConvert.h`, `MiniEngine/Model/AssetBuild/TextureConvert.cpp` | Chunked D3D11 GPU BC6H/BC7 (512x512 tiles + Flush anti-TDR) with 256x256 retry + circuit breaker and TEX_COMPRESS_PARALLEL CPU fallback. |
| `ProgressReporter` | `new` | `MiniEngine/Core/Util/ProgressReporter.h` | Dual-mode console progress bar: live \r updates in TTY and throttled heartbeat lines with ETA in redirected/non-TTY logs. |
| `VirtualLightmapSystem` | `new` | `MiniEngine/Model/BakedGI/VirtualLightmapSystem.h`, `MiniEngine/Model/BakedGI/VirtualLightmapSystem.cpp` | Dual-layer lockstep MegaTexture VLM: Layer 0 BC6H Irradiance + Layer 1 BC7 (Directional Gradient RGB + Static SunVis A); loads 256px tail + v2 VlmInstanceTransform LUT and attaches .vlm.nyxvt to ToasterSoftwareVtSystem. |
| `ProbeVolumeSystem` | `new` | `MiniEngine/Model/BakedGI/ProbeVolumeSystem.h`, `MiniEngine/Model/BakedGI/ProbeVolumeSystem.cpp` | Serves dynamic characters/VFX (SH9 in P2) and Zorah micro-instances; decouples static VLM from dynamic object environment lighting. |
| `IrradianceProbeGrid` | `new` | `MiniEngine/Model/BakedGI/IrradianceProbeGrid.h`, `MiniEngine/Model/BakedGI/IrradianceProbeGrid.cpp` | Promoted to P2: 3D SH9 irradiance grid for dynamic characters; Chebyshev visibility depth atlas added in P3. |
| `ModelConvert` | `modified` | `MiniEngine/Model/AssetBuild/ModelConvert.cpp` | 100% pure CPU cook; adds target-resolution LOD pruning and large-static VLM vs dynamic/micro-instance Probe classification. |
| `MeshletBuilder` | `modified` | `MiniEngine/Model/AssetBuild/MeshletBuilder.h`, `MiniEngine/Model/AssetBuild/MeshletBuilder.cpp` | Lock dedicated LM UV chart seams during LOD simplification and serialize LM UV attributes into .mini. |
| `LightmapUvGenerator` | `new` | `MiniEngine/Model/AssetBuild/LightmapUvGenerator.h`, `MiniEngine/Model/AssetBuild/LightmapUvGenerator.cpp` | CRITICAL P2 GAP FILL: generates deterministic per-mesh non-overlapping LM UV charts (written to .mini PSO_HAS_LM_UV) and area-proportional instance transforms (v2 .vlm.lut.bin) with 4px gutters. |
| `ProxyBvhBuilder` | `new` | `MiniEngine/Model/Baker/ProxyBvhBuilder.h`, `MiniEngine/Model/Baker/ProxyBvhBuilder.cpp` | Adapts C:\virtualLightmaps 4-wide SAH BVH + 30% triangle pre-splitting into multi-BLAS + TLAS over .mini proxy LODs. |
| `IGpuRayTracer` | `interface` | `MiniEngine/Model/Baker/IGpuRayTracer.h` | Full lifecycle interface for headless GPU raytracing (Compute BVH baseline + optional P3 DXR). |
| `ComputeBvhRayTracer` | `new` | `MiniEngine/Model/Baker/ComputeBvhRayTracer.h`, `MiniEngine/Model/Baker/ComputeBvhRayTracer.cpp` | SM 6.2 Compute 4-wide BVH ray tracer with fixed <=64K ray GPU window, per-chunk Flush(true), dynamic m_MaxMicroBatchMs throttling, and OpenMP CPU fallback. |
| `VirtualLightmapBaker` | `new` | `MiniEngine/Model/Baker/VirtualLightmapBaker.h`, `MiniEngine/Model/Baker/VirtualLightmapBaker.cpp` | Offline FP32 accumulation + Feed Cache multi-bounce + variance convergence + bilateral/seam denoise + 4px gutter dilation + DirectXTex BC6H/BC7 export. |
| `PathTracedProbeBaker` | `new` | `MiniEngine/Model/Baker/PathTracedProbeBaker.h`, `MiniEngine/Model/Baker/PathTracedProbeBaker.cpp` | Shares BVH & Feed Cache with VLM baker; outputs SH9 grid in P2 and Chebyshev + LocalReflectionProbes in P3. |
| `DualCurveLodConfig` | `new` | `MiniEngine/Model/VirtualGeometry/BfsIndirectDagCuller.h` | P2.5 near/far dual-curve LOD error profile keeping near combat zone sharp under VG pressure. |
| `StaticMeshBatcher` | `new` | `MiniEngine/Model/AssetBuild/StaticMeshBatcher.h`, `MiniEngine/Model/AssetBuild/StaticMeshBatcher.cpp` | P2.5 streaming 16m XZ spatial-cell static mesh batcher with optional meshopt pre-simplification. |
| `HlodBuilder` | `new` | `MiniEngine/Model/AssetBuild/HlodBuilder.h`, `MiniEngine/Model/AssetBuild/HlodBuilder.cpp` | P2.5 lightweight spatial HLOD builder simplifying coarse leaf groups into root-pinned proxy meshlets + .nyxhlod sidecar. |
| `HlodRuntimeManager` | `new` | `MiniEngine/Model/Scene/HlodRuntimeManager.h`, `MiniEngine/Model/Scene/HlodRuntimeManager.cpp` | P2.5 hysteresis-driven HLOD state manager updating SRV_HLOD_CLUSTER_STATE_BUFFER for wave-uniform InstanceCull gating. |

### Phase P3

| Node | Status | Target Files | Key Notes |
| :--- | :--- | :--- | :--- |
| `LocalReflectionProbeArray` | `new` | `MiniEngine/Model/BakedGI/LocalReflectionProbeArray.h`, `MiniEngine/Model/BakedGI/LocalReflectionProbeArray.cpp` | P3 enhancement: parallax-corrected local specular reflection probes pre-integrated via existing IBLSpecularLDMapCS. |
| `DxrRayQueryTracer` | `new` | `MiniEngine/Model/Baker/DxrRayQueryTracer.h`, `MiniEngine/Model/Baker/DxrRayQueryTracer.cpp` | P3 optional fast path for SM 6.5+ DXR Tier 1.1 hardware; strictly gated outside SM 6.2 path. |

## 5. Performance Profiles & Bidirectional Sync Workflow

- **60fps Action Level Profile**: Snapdragon 8cx Gen 3 (Adreno 690, SM 6.2, ResourceBindingTier 3, UMA), `1280x720 (dynamic scale 540p-720p + spatial upscaler)`, budget `<= 15.0 ms` (hard `16.67 ms`), default `Hybrid`, VLM pool `32-48 MiB`, upload ring `2-4 MiB`.
- **Zorah Stress Profile**: Snapdragon 8cx Gen 3 (16 GB RAM), `960x540`, budget `<= 33.33 ms`, VG chunks `8-16 MiB` (`.mini` page `256 KiB` invariant), LOD error `2.0-3.0 px`.

```powershell
# Full bidirectional audit & derivation preview
python Scripts/uml_sync.py workflow --phase baseline

# Phase gate check (CI returns exit code 1 until all phase invariants & targets pass)
python Scripts/uml_sync.py verify --phase P0

# Derive C++20 stubs & exact modification guide for a phase or single node
python Scripts/uml_sync.py derive --phase P0 --write --out-dir docs/derived_stubs
```
