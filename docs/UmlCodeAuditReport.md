# Nyx UML <-> Code Bidirectional Audit Report (`phase=P2`)

> Generated `2026-12-18T22:38:31` · Spec: [toaster_architecture_spec.json](file:///C:/Nyx/docs/toaster_architecture_spec.json)

## 1. Executive Summary

| Check Category | Passed / Verified | Pending | Failed / Drift |
| :--- | ---: | ---: | ---: |
| **Baseline Spec Anchors** | 19 | 0 | 0 |
| **Architecture Nodes (54)** | 52 | 2 | 0 |
| **Invariants (`INV-001`..`INV-009`)** | 9 | 0 | 0 |
| **Forbidden Boundaries (`forbids` edges)** | 5 | 0 | 0 |

## 2. Live UML Sync Status Map

```mermaid
flowchart LR
    subgraph Apps
        SceneViewer["SceneViewer (P0)"]
        NyxBakerCLI["NyxBakerCLI (P0)"]
        LegacyZlibDep["LegacyZlibDep (P0)"]
    end
    subgraph Core_RHI_Platform
        GraphicsCore["GraphicsCore (P0)"]
        DeviceCaps["DeviceCaps (P0)"]
        SimdPlatform["SimdPlatform (P0)"]
        GpuMemory["GpuMemory (P1)"]
        NyxVtContainer["NyxVtContainer (P2)"]
        DirectXTexBcEncoder["DirectXTexBcEncoder (P2)"]
        ProgressReporter["ProgressReporter (P2)"]
    end
    subgraph Core_ShaderCompiler
        IShaderBackend["IShaderBackend (P0)"]
        RuntimeSlangBackend["RuntimeSlangBackend (P0)"]
        PrecompiledDxilBackend["PrecompiledDxilBackend (P0)"]
        ProgramManager["ProgramManager (P0)"]
        ProgramBinder["ProgramBinder (P0)"]
    end
    subgraph Model_LightingPolicy
        LightingPolicy["LightingPolicy (P0)"]
        SceneManifest["SceneManifest (P0)"]
        DynamicLocalLightArray["DynamicLocalLightArray (P1)"]
    end
    subgraph Model_Rendering_SM62
        Renderer["Renderer (P1)"]
        IDagCuller["IDagCuller (P1)"]
        PersistentDagCuller["PersistentDagCuller (P1)"]
        BfsIndirectDagCuller["BfsIndirectDagCuller (P1)"]
        IVisBufferRasterizer["IVisBufferRasterizer (P1)"]
        MeshShaderVisRasterizer["MeshShaderVisRasterizer (P1)"]
        VertexPullingVisRasterizer["VertexPullingVisRasterizer (P1)"]
        ObjectVelocityPass["ObjectVelocityPass (P1)"]
        IShadowBackend["IShadowBackend (P1)"]
        VsmShadowBackend["VsmShadowBackend (P1)"]
        CsmShadowBackend["CsmShadowBackend (P1)"]
        Reconstruction["Reconstruction (P1)"]
        SpatialUpscalerBackend["SpatialUpscalerBackend (P1)"]
        DualCurveLodConfig["DualCurveLodConfig (P2)"]
    end
    subgraph Model_Streaming_VT
        GeometryStreaming["GeometryStreaming (P1)"]
        TextureStreaming["TextureStreaming (P1)"]
        IVtSystem["IVtSystem (P1)"]
        FullHardwareVtSystem["FullHardwareVtSystem (P1)"]
        ToasterSoftwareVtSystem["ToasterSoftwareVtSystem (P1)"]
        HlodRuntimeManager["HlodRuntimeManager (P2)"]
    end
    subgraph Model_BakedGI_Runtime
        VirtualLightmapSystem["VirtualLightmapSystem (P2)"]
        ProbeVolumeSystem["ProbeVolumeSystem (P2)"]
        IrradianceProbeGrid["IrradianceProbeGrid (P2)"]
        LocalReflectionProbeArray["LocalReflectionProbeArray (P3)"]
    end
    subgraph Model_OfflineBaker
        ModelConvert["ModelConvert (P2)"]
        MeshletBuilder["MeshletBuilder (P2)"]
        LightmapUvGenerator["LightmapUvGenerator (P2)"]
        ProxyBvhBuilder["ProxyBvhBuilder (P2)"]
        IGpuRayTracer["IGpuRayTracer (P2)"]
        ComputeBvhRayTracer["ComputeBvhRayTracer (P2)"]
        DxrRayQueryTracer["DxrRayQueryTracer (P3)"]
        VirtualLightmapBaker["VirtualLightmapBaker (P2)"]
        PathTracedProbeBaker["PathTracedProbeBaker (P2)"]
        MitsubaValidator["MitsubaValidator (P2)"]
        StaticMeshBatcher["StaticMeshBatcher (P2)"]
        HlodBuilder["HlodBuilder (P2)"]
    end
    classDef stVerified fill:#e8f5e9,stroke:#2e7d32,color:#1b5e20
    classDef stPending fill:#eceff1,stroke:#546e7a,color:#263238
    classDef stFail fill:#ffebee,stroke:#c62828,stroke-width:2px,color:#b71c1c
    class SceneViewer stVerified
    class NyxBakerCLI stVerified
    class LegacyZlibDep stVerified
    class GraphicsCore stVerified
    class DeviceCaps stVerified
    class SimdPlatform stVerified
    class GpuMemory stVerified
    class NyxVtContainer stVerified
    class DirectXTexBcEncoder stVerified
    class ProgressReporter stVerified
    class IShaderBackend stVerified
    class RuntimeSlangBackend stVerified
    class PrecompiledDxilBackend stVerified
    class ProgramManager stVerified
    class ProgramBinder stVerified
    class LightingPolicy stVerified
    class SceneManifest stVerified
    class DynamicLocalLightArray stVerified
    class Renderer stVerified
    class IDagCuller stVerified
    class PersistentDagCuller stVerified
    class BfsIndirectDagCuller stVerified
    class IVisBufferRasterizer stVerified
    class MeshShaderVisRasterizer stVerified
    class VertexPullingVisRasterizer stVerified
    class ObjectVelocityPass stVerified
    class IShadowBackend stVerified
    class VsmShadowBackend stVerified
    class CsmShadowBackend stVerified
    class Reconstruction stVerified
    class SpatialUpscalerBackend stVerified
    class GeometryStreaming stVerified
    class TextureStreaming stVerified
    class IVtSystem stVerified
    class FullHardwareVtSystem stVerified
    class ToasterSoftwareVtSystem stVerified
    class VirtualLightmapSystem stVerified
    class ProbeVolumeSystem stVerified
    class IrradianceProbeGrid stVerified
    class LocalReflectionProbeArray stPending
    class ModelConvert stVerified
    class MeshletBuilder stVerified
    class LightmapUvGenerator stVerified
    class ProxyBvhBuilder stVerified
    class IGpuRayTracer stVerified
    class ComputeBvhRayTracer stVerified
    class DxrRayQueryTracer stPending
    class VirtualLightmapBaker stVerified
    class PathTracedProbeBaker stVerified
    class MitsubaValidator stVerified
    class DualCurveLodConfig stVerified
    class StaticMeshBatcher stVerified
    class HlodBuilder stVerified
    class HlodRuntimeManager stVerified
```

## 3. Invariant Verification (`INV-001`..`INV-009`)

| ID | Phase | Status | Hits | Rule | Remediation |
| :--- | :---: | :---: | ---: | :--- | :--- |
| `INV-001` | `P0` | **PASS** | 0 | Dead zlib-msvc-x64 dependency removed | Remove dead zlib-msvc-x64 / zlibstatic.lib references (FileUtility.cpp already migrated to lz4). |
| `INV-002` | `P0` | **PASS** | 0 | ProgramBinder decoupled from slang.h | Replace slang::TypeReflection::ScalarType in ProgramBinder.cpp with engine-owned ProgramScalarType. |
| `INV-003` | `P0` | **PASS** | 0 | No raw x86 SIMD intrinsics outside SimdPlatform.h | Migrate SSE/AVX/F16C intrinsics to DirectXMath or SimdPlatform.h portable wrappers. |
| `INV-004` | `P0` | **PASS** | 0 | Headless initialization & CPU AssetBuild isolation | Ensure AssetBuild never touches window/Display/ImGui and add Graphics::InitializeHeadless() in GraphicsCore.h. |
| `INV-005` | `P1` | **PASS** | 0 | .mini 256 KiB page size preserved | Keep kPageSizeInBytes = 256 KiB intact for .mini compatibility; only adjust kChunkSizeInBytes (8-16 MiB). |
| `INV-006` | `P1` | **PASS** | 0 | SM 6.2 shader compliance in shared & Toaster shaders | Use pure 32-bit triangle unpacking in GeometryCommon.slang; ensure BfsDagCull & VBufferVS avoid SM 6.5/6.6 features and while(true). |
| `INV-007` | `P1` | **PASS** | 0 | Downstream ObjectVelocity adapted for 32-bit VisBuffer + HW Depth | Update ObjectVelocity.slang so SM 6.2 mode reads depth from g_SceneDepth instead of Texture2D<uint2> g_VBuffer.y. |
| `INV-008` | `P1` | **PASS** | 0 | Hybrid mode avoids 4K FillLightGrid via CBV DynamicLocalLightArray | Evaluate up to 16 unshadowed dynamic local lights directly from CBV in DeferredLighting.slang when in Hybrid mode. |
| `INV-009` | `P2` | **PASS** | 0 | Dual-shadow min() composition & dedicated LM UV closure | Combine static VLM sun visibility and dynamic-caster CSM via min(StaticSunVis, DynamicSunVis) to prevent double-darkening. |

### Pinpoint `file:line` Diagnostics for Invariants


## 4. Node Target Readiness (`derive` Backlog)

| Node | Phase | Sync State | Sample Finding / File |
| :--- | :---: | :---: | :--- |
| `SceneViewer` | `P0` | `VERIFIED` | All checks satisfied |
| `NyxBakerCLI` | `P0` | `VERIFIED` | All checks satisfied |
| `LegacyZlibDep` | `P0` | `VERIFIED` | All checks satisfied |
| `GraphicsCore` | `P0` | `VERIFIED` | All checks satisfied |
| `DeviceCaps` | `P0` | `VERIFIED` | All checks satisfied |
| `SimdPlatform` | `P0` | `VERIFIED` | All checks satisfied |
| `GpuMemory` | `P1` | `VERIFIED` | All checks satisfied |
| `NyxVtContainer` | `P2` | `VERIFIED` | All checks satisfied |
| `DirectXTexBcEncoder` | `P2` | `VERIFIED` | All checks satisfied |
| `ProgressReporter` | `P2` | `VERIFIED` | All checks satisfied |
| `IShaderBackend` | `P0` | `VERIFIED` | All checks satisfied |
| `RuntimeSlangBackend` | `P0` | `VERIFIED` | All checks satisfied |
| `PrecompiledDxilBackend` | `P0` | `VERIFIED` | All checks satisfied |
| `ProgramManager` | `P0` | `VERIFIED` | All checks satisfied |
| `ProgramBinder` | `P0` | `VERIFIED` | All checks satisfied |
| `LightingPolicy` | `P0` | `VERIFIED` | All checks satisfied |
| `SceneManifest` | `P0` | `VERIFIED` | All checks satisfied |
| `DynamicLocalLightArray` | `P1` | `VERIFIED` | All checks satisfied |
| `Renderer` | `P1` | `VERIFIED` | All checks satisfied |
| `IDagCuller` | `P1` | `VERIFIED` | All checks satisfied |
| `PersistentDagCuller` | `P1` | `VERIFIED` | All checks satisfied |
| `BfsIndirectDagCuller` | `P1` | `VERIFIED` | All checks satisfied |
| `IVisBufferRasterizer` | `P1` | `VERIFIED` | All checks satisfied |
| `MeshShaderVisRasterizer` | `P1` | `VERIFIED` | All checks satisfied |
| `VertexPullingVisRasterizer` | `P1` | `VERIFIED` | All checks satisfied |
| `ObjectVelocityPass` | `P1` | `VERIFIED` | All checks satisfied |
| `IShadowBackend` | `P1` | `VERIFIED` | All checks satisfied |
| `VsmShadowBackend` | `P1` | `VERIFIED` | All checks satisfied |
| `CsmShadowBackend` | `P1` | `VERIFIED` | All checks satisfied |
| `Reconstruction` | `P1` | `VERIFIED` | All checks satisfied |
| `SpatialUpscalerBackend` | `P1` | `VERIFIED` | All checks satisfied |
| `GeometryStreaming` | `P1` | `VERIFIED` | All checks satisfied |
| `TextureStreaming` | `P1` | `VERIFIED` | All checks satisfied |
| `IVtSystem` | `P1` | `VERIFIED` | All checks satisfied |
| `FullHardwareVtSystem` | `P1` | `VERIFIED` | All checks satisfied |
| `ToasterSoftwareVtSystem` | `P1` | `VERIFIED` | All checks satisfied |
| `VirtualLightmapSystem` | `P2` | `VERIFIED` | All checks satisfied |
| `ProbeVolumeSystem` | `P2` | `VERIFIED` | All checks satisfied |
| `IrradianceProbeGrid` | `P2` | `VERIFIED` | All checks satisfied |
| `LocalReflectionProbeArray` | `P3` | `PENDING_IMPL` | [MiniEngine/Model/BakedGI/LocalReflectionProbeArray.h:1](file:///C:/Nyx/MiniEngine/Model/BakedGI/LocalReflectionProbeArray.h#L1) — Target file not created yet |
| `ModelConvert` | `P2` | `VERIFIED` | All checks satisfied |
| `MeshletBuilder` | `P2` | `VERIFIED` | All checks satisfied |
| `LightmapUvGenerator` | `P2` | `VERIFIED` | All checks satisfied |
| `ProxyBvhBuilder` | `P2` | `VERIFIED` | All checks satisfied |
| `IGpuRayTracer` | `P2` | `VERIFIED` | All checks satisfied |
| `ComputeBvhRayTracer` | `P2` | `VERIFIED` | All checks satisfied |
| `DxrRayQueryTracer` | `P3` | `PENDING_IMPL` | [MiniEngine/Model/Baker/DxrRayQueryTracer.h:1](file:///C:/Nyx/MiniEngine/Model/Baker/DxrRayQueryTracer.h#L1) — Target file not created yet |
| `VirtualLightmapBaker` | `P2` | `VERIFIED` | All checks satisfied |
| `PathTracedProbeBaker` | `P2` | `VERIFIED` | All checks satisfied |
| `MitsubaValidator` | `P2` | `VERIFIED` | All checks satisfied |
| `DualCurveLodConfig` | `P2` | `VERIFIED` | All checks satisfied |
| `StaticMeshBatcher` | `P2` | `VERIFIED` | All checks satisfied |
| `HlodBuilder` | `P2` | `VERIFIED` | All checks satisfied |
| `HlodRuntimeManager` | `P2` | `VERIFIED` | All checks satisfied |
