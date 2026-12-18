# Reverse-Extracted Code UML Snapshot

> Generated at `2026-12-18T22:38:31` from live source under `MiniEngine/`.

- Scanned files: **516**
- Extracted classes/structs: **548**
- Extracted namespace blocks: **207**
- Active `#include` directives: **2050**
- Shader capability markers: **58**

## Extracted Module & Type Overview

```mermaid
classDiagram
    direction LR
    namespace MiniEngine_BakerCLI_Main_cpp {
        class MiniEngine_BakerCLI_Main_cpp__BakerCliOptions
        class MiniEngine_BakerCLI_Main_cpp__NyxBakerCLI
    }
    namespace MiniEngine_Core_Framework {
        class MiniEngine_Core_Framework__BaseCamera
        class MiniEngine_Core_Framework__Camera
        class MiniEngine_Core_Framework__CameraController
        class MiniEngine_Core_Framework__FlyingFPSCamera
        class MiniEngine_Core_Framework__OrbitCamera
        class MiniEngine_Core_Framework__PixelSize
        class MiniEngine_Core_Framework__FrameResolution
        class MiniEngine_Core_Framework__StatHistory
        class MiniEngine_Core_Framework__StatPlot
        class MiniEngine_Core_Framework__StatGraph
        class MiniEngine_Core_Framework__GraphManager
        class MiniEngine_Core_Framework__GpuTimer
        class MiniEngine_Core_Framework__NestedTimingTree
        class MiniEngine_Core_Framework__ScopedTimer
        class MiniEngine_Core_Framework__VariableGroup
        class MiniEngine_Core_Framework__EngineVar
        class MiniEngine_Core_Framework__ReadOnlyVar
    }
    namespace MiniEngine_Core_Math {
        class MiniEngine_Core_Math__AxisAlignedBox
        class MiniEngine_Core_Math__OrientedBox
        class MiniEngine_Core_Math__BoundingPlane
        class MiniEngine_Core_Math__BoundingSphere
        class MiniEngine_Core_Math__Frustum
        class MiniEngine_Core_Math__Quaternion
        class MiniEngine_Core_Math__RandomNumberGenerator
        class MiniEngine_Core_Math__Scalar
        class MiniEngine_Core_Math__OrthogonalTransform
        class MiniEngine_Core_Math__ScaleAndTranslation
        class MiniEngine_Core_Math__UniformTransform
        class MiniEngine_Core_Math__AffineTransform
        class MiniEngine_Core_Math__Vector3
        class MiniEngine_Core_Math__Vector4
        class MiniEngine_Core_Math__BoolVector
    }
    namespace MiniEngine_Core_PostProcess {
        class MiniEngine_Core_PostProcess__CubeVertex
        class MiniEngine_Core_PostProcess__Context
        class MiniEngine_Core_PostProcess__Status
        class MiniEngine_Core_PostProcess__ParticleEffect
        class MiniEngine_Core_PostProcess__CBChangesPerView
        class MiniEngine_Core_PostProcess__ParticleEffectProperties
        class MiniEngine_Core_PostProcess__ParticleSpawnData
        class MiniEngine_Core_PostProcess__ParticleMotion
        class MiniEngine_Core_PostProcess__ParticleVertex
        class MiniEngine_Core_PostProcess__ParticleScreenData
        class MiniEngine_Core_PostProcess__EffectiveBloomParams
        class MiniEngine_Core_PostProcess__ReconstructionSettings
        class MiniEngine_Core_PostProcess__SpatialUpscalerBackend
        class MiniEngine_Core_PostProcess__JitterOffset
        class MiniEngine_Core_PostProcess__TemporalFrameState
        class MiniEngine_Core_PostProcess__XeGTAOConstants
    }
    namespace MiniEngine_Core_RHI {
        class MiniEngine_Core_RHI__BuddyBlock
        class MiniEngine_Core_RHI__BuddyAllocator
        class MiniEngine_Core_RHI__Color
        class MiniEngine_Core_RHI__ColorBuffer
        class MiniEngine_Core_RHI__CommandAllocatorPool
        class MiniEngine_Core_RHI__DWParam
        class MiniEngine_Core_RHI__ContextManager
        class MiniEngine_Core_RHI__NonCopyable
        class MiniEngine_Core_RHI__CommandContext
        class MiniEngine_Core_RHI__GraphicsContext
        class MiniEngine_Core_RHI__ComputeContext
        class MiniEngine_Core_RHI__CommandQueue
        class MiniEngine_Core_RHI__CommandListManager
        class MiniEngine_Core_RHI__IndirectParameter
        class MiniEngine_Core_RHI__CommandSignature
        class MiniEngine_Core_RHI__DDS_PIXELFORMAT
        class MiniEngine_Core_RHI__DDS_HEADER
        class MiniEngine_Core_RHI__DDS_HEADER_DXT10
    }
    namespace MiniEngine_Core_ShaderCompiler {
        class MiniEngine_Core_ShaderCompiler__IShaderBackend
        class MiniEngine_Core_ShaderCompiler__PrecompiledDxilBackend
        class MiniEngine_Core_ShaderCompiler__ShaderArchiveHeader
        class MiniEngine_Core_ShaderCompiler__DxilEntry
        class MiniEngine_Core_ShaderCompiler__Program
        class MiniEngine_Core_ShaderCompiler__Bytecode
        class MiniEngine_Core_ShaderCompiler__SlangDescriptorHandle
        class MiniEngine_Core_ShaderCompiler__ProgramVar
        class MiniEngine_Core_ShaderCompiler__ProgramBinder
        class MiniEngine_Core_ShaderCompiler__UniformBindingData
        class MiniEngine_Core_ShaderCompiler__ProgramDesc
        class MiniEngine_Core_ShaderCompiler__EntryPoint
        class MiniEngine_Core_ShaderCompiler__Define
        class MiniEngine_Core_ShaderCompiler__StaticSampler
        class MiniEngine_Core_ShaderCompiler__ProgramManager
        class MiniEngine_Core_ShaderCompiler__ProgramReflectionBuilder
        class MiniEngine_Core_ShaderCompiler__ProgramBinding
        class MiniEngine_Core_ShaderCompiler__ProgramVarOffset
    }
    namespace MiniEngine_Core_Shaders {
        class MiniEngine_Core_Shaders__ParticleSpawnData
        class MiniEngine_Core_Shaders__ParticleMotion
        class MiniEngine_Core_Shaders__ParticleVertexOutput
        class MiniEngine_Core_Shaders__ParticleVertex
        class MiniEngine_Core_Shaders__ParticleScreenData
        class MiniEngine_Core_Shaders__VSOutput
        class MiniEngine_Core_Shaders__PS_INPUT
        class MiniEngine_Core_Shaders__VS_INPUT
        class MiniEngine_Core_Shaders__VS_OUTPUT
        class MiniEngine_Core_Shaders__XeGTAOConstants
    }
    namespace MiniEngine_Core_Util {
        class MiniEngine_Core_Util__ProgressReporter
    }
    namespace MiniEngine_Core_d3dx12_h {
        class MiniEngine_Core_d3dx12_h__CD3DX12_DEFAULT
        class MiniEngine_Core_d3dx12_h__CD3DX12_RECT
        class MiniEngine_Core_d3dx12_h__CD3DX12_VIEWPORT
        class MiniEngine_Core_d3dx12_h__CD3DX12_BOX
        class MiniEngine_Core_d3dx12_h__CD3DX12_DEPTH_STENCIL_DESC
        class MiniEngine_Core_d3dx12_h__CD3DX12_DEPTH_STENCIL_DESC1
        class MiniEngine_Core_d3dx12_h__CD3DX12_BLEND_DESC
        class MiniEngine_Core_d3dx12_h__CD3DX12_RASTERIZER_DESC
        class MiniEngine_Core_d3dx12_h__CD3DX12_RESOURCE_ALLOCATION_INFO
        class MiniEngine_Core_d3dx12_h__CD3DX12_HEAP_PROPERTIES
        class MiniEngine_Core_d3dx12_h__CD3DX12_HEAP_DESC
        class MiniEngine_Core_d3dx12_h__CD3DX12_CLEAR_VALUE
        class MiniEngine_Core_d3dx12_h__CD3DX12_RANGE
        class MiniEngine_Core_d3dx12_h__CD3DX12_RANGE_UINT64
        class MiniEngine_Core_d3dx12_h__CD3DX12_SUBRESOURCE_RANGE_UINT64
        class MiniEngine_Core_d3dx12_h__CD3DX12_SHADER_BYTECODE
        class MiniEngine_Core_d3dx12_h__CD3DX12_TILED_RESOURCE_COORDINATE
        class MiniEngine_Core_d3dx12_h__CD3DX12_TILE_REGION_SIZE
    }
    namespace MiniEngine_Model_AssetBuild {
        class MiniEngine_Model_AssetBuild__Accessor
        class MiniEngine_Model_AssetBuild__Primitive
        class MiniEngine_Model_AssetBuild__Material
        class MiniEngine_Model_AssetBuild__AnimChannel
        class MiniEngine_Model_AssetBuild__AnimSampler
        class MiniEngine_Model_AssetBuild__GltfAsset
        class MiniEngine_Model_AssetBuild__OptimizeVertexData
        class MiniEngine_Model_AssetBuild__IndexSortCompareIndexed
        class MiniEngine_Model_AssetBuild__FaceValenceSort
        class MiniEngine_Model_AssetBuild__MeshChartWork
        class MiniEngine_Model_AssetBuild__TriInfo
        class MiniEngine_Model_AssetBuild__PlacedRect
        class MiniEngine_Model_AssetBuild__VlmInstanceTransform
        class MiniEngine_Model_AssetBuild__VlmChartLutEntry
        class MiniEngine_Model_AssetBuild__MeshPrimitiveLmInput
        class MiniEngine_Model_AssetBuild__MeshPrimitiveLmOutput
        class MiniEngine_Model_AssetBuild__LightmapChart
        class MiniEngine_Model_AssetBuild__LightmapUvMeshInput
    }
    namespace MiniEngine_Model_BakedGI {
        class MiniEngine_Model_BakedGI__IrradianceProbeGrid
        class MiniEngine_Model_BakedGI__ProbeVolumeSystem
        class MiniEngine_Model_BakedGI__VlmInstanceLutFileHeader
        class MiniEngine_Model_BakedGI__VirtualLightmapSystem
    }
    namespace MiniEngine_Model_Baker {
        class MiniEngine_Model_Baker__GpuTrianglePacked
        class MiniEngine_Model_Baker__RayTracerCaps
        class MiniEngine_Model_Baker__BakerRay
        class MiniEngine_Model_Baker__BakerHit
        class MiniEngine_Model_Baker__IGpuRayTracer
        class MiniEngine_Model_Baker__ProbeArchiveHeader
        class MiniEngine_Model_Baker__Sh9ProbeRecord
        class MiniEngine_Model_Baker__ProbeBakeConfig
        class MiniEngine_Model_Baker__PathTracedProbeBaker
        class MiniEngine_Model_Baker__Aabb
        class MiniEngine_Model_Baker__Bvh2Node
        class MiniEngine_Model_Baker__BuildRef
        class MiniEngine_Model_Baker__ProxyNodeRef
        class MiniEngine_Model_Baker__CachedMeshLm
        class MiniEngine_Model_Baker__PrimData
        class MiniEngine_Model_Baker__AreaRankedTri
        class MiniEngine_Model_Baker__Bvh4Triangle
        class MiniEngine_Model_Baker__Bvh4Node
    }
    namespace MiniEngine_Model_Scene {
        class MiniEngine_Model_Scene__AnimationCurve
        class MiniEngine_Model_Scene__AnimationSet
        class MiniEngine_Model_Scene__AnimationState
        class MiniEngine_Model_Scene__InstanceConstants
        class MiniEngine_Model_Scene__MeshConstants
        class MiniEngine_Model_Scene__MaterialConstants
        class MiniEngine_Model_Scene__HybridDynamicLight
        class MiniEngine_Model_Scene__DynamicLocalLightArray
        class MiniEngine_Model_Scene__InstanceAllocation
        class MiniEngine_Model_Scene__IVisBufferRasterizer
        class MiniEngine_Model_Scene__LightingPolicy
        class MiniEngine_Model_Scene__LightData
        class MiniEngine_Model_Scene__Mesh
        class MiniEngine_Model_Scene__Draw
        class MiniEngine_Model_Scene__GraphNode
        class MiniEngine_Model_Scene__Joint
        class MiniEngine_Model_Scene__CameraData
        class MiniEngine_Model_Scene__Model
    }
    namespace MiniEngine_Model_Shaders {
        class MiniEngine_Model_Shaders__Bvh4NodeGpu
        class MiniEngine_Model_Shaders__Bvh4TriangleGpu
        class MiniEngine_Model_Shaders__BakerRayGpu
        class MiniEngine_Model_Shaders__BakerHitGpu
        class MiniEngine_Model_Shaders__Trace4WideBvhConstants
        class MiniEngine_Model_Shaders__CommonResourcesConstants
        class MiniEngine_Model_Shaders__InstanceConstant
        class MiniEngine_Model_Shaders__MeshConstant
        class MiniEngine_Model_Shaders__MaterialConstant
        class MiniEngine_Model_Shaders__Joint
        class MiniEngine_Model_Shaders__IndirectCommand
        class MiniEngine_Model_Shaders__DispatchMeshCommand
        class MiniEngine_Model_Shaders__LightData
        class MiniEngine_Model_Shaders__CullCommonContext
        class MiniEngine_Model_Shaders__BaseColorUvBlock
        class MiniEngine_Model_Shaders__MeshletAttributeLayout
        class MiniEngine_Model_Shaders__VertexAttributes
        class MiniEngine_Model_Shaders__ObjectMotionData
    }
    namespace MiniEngine_Model_Shared {
        class MiniEngine_Model_Shared__CompressedUvHeaderCPU
        class MiniEngine_Model_Shared__CompressedUvHeader
        class MiniEngine_Model_Shared__Compressed1HeaderCPU
        class MiniEngine_Model_Shared__Compressed1Header
        class MiniEngine_Model_Shared__MaterialTextureBinding
        class MiniEngine_Model_Shared__HierarchyNode
        class MiniEngine_Model_Shared__GroupHeader
        class MiniEngine_Model_Shared__MeshletHeader
        class MiniEngine_Model_Shared__GroupDataLocation
        class MiniEngine_Model_Shared__GroupMetadata
        class MiniEngine_Model_Shared__PageMetadata
        class MiniEngine_Model_Shared__PageCompressionInfo
        class MiniEngine_Model_Shared__DrawItem
        class MiniEngine_Model_Shared__VisibleMeshletPayload
        class MiniEngine_Model_Shared__QueuePassState
    }
    namespace MiniEngine_Model_VSM {
        class MiniEngine_Model_VSM__IShadowBackend
        class MiniEngine_Model_VSM__VsmCullResources
        class MiniEngine_Model_VSM__DirectionalVsmLevelDepthState
        class MiniEngine_Model_VSM__DirectionalResidencySlot
        class MiniEngine_Model_VSM__PageStatisticsReadbackSlot
        class MiniEngine_Model_VSM__PageStatistics
        class MiniEngine_Model_VSM__DirectionalVsmClipmapDesc
        class MiniEngine_Model_VSM__DirectionalVsmAddressDesc
        class MiniEngine_Model_VSM__LocalVsmViewDesc
    }
    namespace MiniEngine_Model_VirtualGeometry {
        class MiniEngine_Model_VirtualGeometry__BfsDagCullBudget
        class MiniEngine_Model_VirtualGeometry__GeometryPackingGroup
        class MiniEngine_Model_VirtualGeometry__GeometryPageLayout
        class MiniEngine_Model_VirtualGeometry__ChunkLifetime
        class MiniEngine_Model_VirtualGeometry__PageResidency
        class MiniEngine_Model_VirtualGeometry__ActiveGroupRequest
        class MiniEngine_Model_VirtualGeometry__LoadedPage
        class MiniEngine_Model_VirtualGeometry__IORequest
        class MiniEngine_Model_VirtualGeometry__EventHandle
        class MiniEngine_Model_VirtualGeometry__OverlappedPageFile
        class MiniEngine_Model_VirtualGeometry__PageReader
        class MiniEngine_Model_VirtualGeometry__PageIO
        class MiniEngine_Model_VirtualGeometry__Worker
        class MiniEngine_Model_VirtualGeometry__ChunkBudgetConfig
        class MiniEngine_Model_VirtualGeometry__StreamingStats
        class MiniEngine_Model_VirtualGeometry__IDagCuller
    }
    namespace MiniEngine_Model_VirtualTexture {
        class MiniEngine_Model_VirtualTexture__IVtSystem
        class MiniEngine_Model_VirtualTexture__MaterialDescriptorLookup
        class MiniEngine_Model_VirtualTexture__TextureTilingLayout
        class MiniEngine_Model_VirtualTexture__VirtualTileCoord
        class MiniEngine_Model_VirtualTexture__FeedbackGridDesc
        class MiniEngine_Model_VirtualTexture__SparseTextureCreateOptions
        class MiniEngine_Model_VirtualTexture__SparseTexture
        class MiniEngine_Model_VirtualTexture__AxisTileRange
        class MiniEngine_Model_VirtualTexture__FeedbackReadbackResult
        class MiniEngine_Model_VirtualTexture__FeedbackCollector
        class MiniEngine_Model_VirtualTexture__RegisteredEntry
        class MiniEngine_Model_VirtualTexture__CapturedEntry
        class MiniEngine_Model_VirtualTexture__ReadbackSlot
        class MiniEngine_Model_VirtualTexture__RetiredBuffer
        class MiniEngine_Model_VirtualTexture__PressurePolicy
        class MiniEngine_Model_VirtualTexture__TileSlotRef
        class MiniEngine_Model_VirtualTexture__ResidentRef
        class MiniEngine_Model_VirtualTexture__HeapChunk
    }
    namespace MiniEngine_SceneViewer_Animateable_h {
        class MiniEngine_SceneViewer_Animateable_h__Animateable
    }
    namespace MiniEngine_SceneViewer_Main_cpp {
        class MiniEngine_SceneViewer_Main_cpp__SceneViewer
        class MiniEngine_SceneViewer_Main_cpp__VramSegment
    }
```

## Shader SM 6.3-6.6 Feature Markers Detected

| Marker | File | Line |
| :--- | :--- | ---: |
| `shader:compute` | [MiniEngine/Model/Shaders/Baker/Trace4WideBvh.slang](file:///C:/Nyx/MiniEngine/Model/Shaders/Baker/Trace4WideBvh.slang#L76) | 76 |
| `uint64_t` | [MiniEngine/Model/Shaders/Common/CommonResources.slang](file:///C:/Nyx/MiniEngine/Model/Shaders/Common/CommonResources.slang#L488) | 488 |
| `RWTexture2D<uint64_t>` | [MiniEngine/Model/Shaders/Common/CommonResources.slang](file:///C:/Nyx/MiniEngine/Model/Shaders/Common/CommonResources.slang#L488) | 488 |
| `uint64_t` | [MiniEngine/Model/Shaders/Common/CommonResources.slang](file:///C:/Nyx/MiniEngine/Model/Shaders/Common/CommonResources.slang#L490) | 490 |
| `RWTexture2D<uint64_t>` | [MiniEngine/Model/Shaders/Common/CommonResources.slang](file:///C:/Nyx/MiniEngine/Model/Shaders/Common/CommonResources.slang#L490) | 490 |
| `FeedbackTexture2D` | [MiniEngine/Model/Shaders/Common/CommonResources.slang](file:///C:/Nyx/MiniEngine/Model/Shaders/Common/CommonResources.slang#L702) | 702 |
| `FeedbackTexture2D` | [MiniEngine/Model/Shaders/Common/CommonResources.slang](file:///C:/Nyx/MiniEngine/Model/Shaders/Common/CommonResources.slang#L703) | 703 |
| `shader:compute` | [MiniEngine/Model/Shaders/Lighting/DeferredLighting.slang](file:///C:/Nyx/MiniEngine/Model/Shaders/Lighting/DeferredLighting.slang#L504) | 504 |
| `shader:compute` | [MiniEngine/Model/Shaders/Lighting/FillLightGrid.slang](file:///C:/Nyx/MiniEngine/Model/Shaders/Lighting/FillLightGrid.slang#L49) | 49 |
| `shader:vertex` | [MiniEngine/Model/Shaders/Lighting/Skybox.slang](file:///C:/Nyx/MiniEngine/Model/Shaders/Lighting/Skybox.slang#L33) | 33 |
| `shader:fragment` | [MiniEngine/Model/Shaders/Lighting/Skybox.slang](file:///C:/Nyx/MiniEngine/Model/Shaders/Lighting/Skybox.slang#L51) | 51 |
| `shader:compute` | [MiniEngine/Model/Shaders/VirtualGeometry/BfsDagCull.slang](file:///C:/Nyx/MiniEngine/Model/Shaders/VirtualGeometry/BfsDagCull.slang#L29) | 29 |
| `shader:compute` | [MiniEngine/Model/Shaders/VirtualGeometry/BfsDagCull.slang](file:///C:/Nyx/MiniEngine/Model/Shaders/VirtualGeometry/BfsDagCull.slang#L39) | 39 |
| `shader:compute` | [MiniEngine/Model/Shaders/VirtualGeometry/BfsDagCull.slang](file:///C:/Nyx/MiniEngine/Model/Shaders/VirtualGeometry/BfsDagCull.slang#L50) | 50 |
| `shader:compute` | [MiniEngine/Model/Shaders/VirtualGeometry/BfsDagCull.slang](file:///C:/Nyx/MiniEngine/Model/Shaders/VirtualGeometry/BfsDagCull.slang#L129) | 129 |
| `shader:compute` | [MiniEngine/Model/Shaders/VirtualGeometry/BfsDagCull.slang](file:///C:/Nyx/MiniEngine/Model/Shaders/VirtualGeometry/BfsDagCull.slang#L218) | 218 |
| `shader:compute` | [MiniEngine/Model/Shaders/VirtualGeometry/DAGCull.slang](file:///C:/Nyx/MiniEngine/Model/Shaders/VirtualGeometry/DAGCull.slang#L475) | 475 |
| `while(true)` | [MiniEngine/Model/Shaders/VirtualGeometry/DAGCull.slang](file:///C:/Nyx/MiniEngine/Model/Shaders/VirtualGeometry/DAGCull.slang#L494) | 494 |
| `shader:vertex` | [MiniEngine/Model/Shaders/VirtualGeometry/ExportDepth.slang](file:///C:/Nyx/MiniEngine/Model/Shaders/VirtualGeometry/ExportDepth.slang#L22) | 22 |
| `shader:fragment` | [MiniEngine/Model/Shaders/VirtualGeometry/ExportDepth.slang](file:///C:/Nyx/MiniEngine/Model/Shaders/VirtualGeometry/ExportDepth.slang#L35) | 35 |
| `shader:compute` | [MiniEngine/Model/Shaders/VirtualGeometry/InstanceCull.slang](file:///C:/Nyx/MiniEngine/Model/Shaders/VirtualGeometry/InstanceCull.slang#L44) | 44 |
| `shader:compute` | [MiniEngine/Model/Shaders/VirtualGeometry/MeshBufferGen.slang](file:///C:/Nyx/MiniEngine/Model/Shaders/VirtualGeometry/MeshBufferGen.slang#L10) | 10 |
| `shader:compute` | [MiniEngine/Model/Shaders/VirtualGeometry/ObjectVelocity.slang](file:///C:/Nyx/MiniEngine/Model/Shaders/VirtualGeometry/ObjectVelocity.slang#L30) | 30 |
| `FeedbackTexture2D` | [MiniEngine/Model/Shaders/VirtualGeometry/ResolveVBufferToGBuffer.slang](file:///C:/Nyx/MiniEngine/Model/Shaders/VirtualGeometry/ResolveVBufferToGBuffer.slang#L87) | 87 |
| `FeedbackTexture2D` | [MiniEngine/Model/Shaders/VirtualGeometry/ResolveVBufferToGBuffer.slang](file:///C:/Nyx/MiniEngine/Model/Shaders/VirtualGeometry/ResolveVBufferToGBuffer.slang#L88) | 88 |
| `shader:compute` | [MiniEngine/Model/Shaders/VirtualGeometry/ResolveVBufferToGBuffer.slang](file:///C:/Nyx/MiniEngine/Model/Shaders/VirtualGeometry/ResolveVBufferToGBuffer.slang#L358) | 358 |
| `shader:mesh` | [MiniEngine/Model/Shaders/VirtualGeometry/VBufferMesh.slang](file:///C:/Nyx/MiniEngine/Model/Shaders/VirtualGeometry/VBufferMesh.slang#L82) | 82 |
| `shader:fragment` | [MiniEngine/Model/Shaders/VirtualGeometry/VBufferMesh.slang](file:///C:/Nyx/MiniEngine/Model/Shaders/VirtualGeometry/VBufferMesh.slang#L255) | 255 |
| `uint64_t` | [MiniEngine/Model/Shaders/VirtualGeometry/VBufferMesh.slang](file:///C:/Nyx/MiniEngine/Model/Shaders/VirtualGeometry/VBufferMesh.slang#L285) | 285 |
| `uint64_t` | [MiniEngine/Model/Shaders/VirtualGeometry/VBufferMesh.slang](file:///C:/Nyx/MiniEngine/Model/Shaders/VirtualGeometry/VBufferMesh.slang#L288) | 288 |
| `RWTexture2D<uint64_t>` | [MiniEngine/Model/Shaders/VirtualGeometry/VBufferMesh.slang](file:///C:/Nyx/MiniEngine/Model/Shaders/VirtualGeometry/VBufferMesh.slang#L288) | 288 |
| `shader:vertex` | [MiniEngine/Model/Shaders/VirtualGeometry/VBufferVS.slang](file:///C:/Nyx/MiniEngine/Model/Shaders/VirtualGeometry/VBufferVS.slang#L68) | 68 |
| `shader:pixel` | [MiniEngine/Model/Shaders/VirtualGeometry/VBufferVS.slang](file:///C:/Nyx/MiniEngine/Model/Shaders/VirtualGeometry/VBufferVS.slang#L155) | 155 |
| `shader:pixel` | [MiniEngine/Model/Shaders/VirtualGeometry/VBufferVS.slang](file:///C:/Nyx/MiniEngine/Model/Shaders/VirtualGeometry/VBufferVS.slang#L164) | 164 |
| `shader:compute` | [MiniEngine/Model/Shaders/VSM/BuildVsmCullDispatchArgs.slang](file:///C:/Nyx/MiniEngine/Model/Shaders/VSM/BuildVsmCullDispatchArgs.slang#L14) | 14 |
| `shader:compute` | [MiniEngine/Model/Shaders/VSM/BuildVsmPageFlags.slang](file:///C:/Nyx/MiniEngine/Model/Shaders/VSM/BuildVsmPageFlags.slang#L31) | 31 |
| `shader:compute` | [MiniEngine/Model/Shaders/VSM/BuildVsmPageFlags.slang](file:///C:/Nyx/MiniEngine/Model/Shaders/VSM/BuildVsmPageFlags.slang#L50) | 50 |
| `shader:compute` | [MiniEngine/Model/Shaders/VSM/BuildVsmPageFlags.slang](file:///C:/Nyx/MiniEngine/Model/Shaders/VSM/BuildVsmPageFlags.slang#L75) | 75 |
| `shader:compute` | [MiniEngine/Model/Shaders/VSM/BuildVsmPhysicalPageRenderData.slang](file:///C:/Nyx/MiniEngine/Model/Shaders/VSM/BuildVsmPhysicalPageRenderData.slang#L117) | 117 |
| `shader:compute` | [MiniEngine/Model/Shaders/VSM/BuildVsmRasterDispatchArgs.slang](file:///C:/Nyx/MiniEngine/Model/Shaders/VSM/BuildVsmRasterDispatchArgs.slang#L12) | 12 |
| `shader:vertex` | [MiniEngine/Model/Shaders/VSM/ClearVsmPhysicalPage.slang](file:///C:/Nyx/MiniEngine/Model/Shaders/VSM/ClearVsmPhysicalPage.slang#L19) | 19 |
| `shader:compute` | [MiniEngine/Model/Shaders/VSM/MarkVsmPages.slang](file:///C:/Nyx/MiniEngine/Model/Shaders/VSM/MarkVsmPages.slang#L82) | 82 |
| `shader:compute` | [MiniEngine/Model/Shaders/VSM/MarkVsmPages.slang](file:///C:/Nyx/MiniEngine/Model/Shaders/VSM/MarkVsmPages.slang#L111) | 111 |
| `shader:compute` | [MiniEngine/Model/Shaders/VSM/VsmCacheInvalidation.slang](file:///C:/Nyx/MiniEngine/Model/Shaders/VSM/VsmCacheInvalidation.slang#L15) | 15 |
| `shader:compute` | [MiniEngine/Model/Shaders/VSM/VsmDAGCull.slang](file:///C:/Nyx/MiniEngine/Model/Shaders/VSM/VsmDAGCull.slang#L626) | 626 |
| `while(true)` | [MiniEngine/Model/Shaders/VSM/VsmDAGCull.slang](file:///C:/Nyx/MiniEngine/Model/Shaders/VSM/VsmDAGCull.slang#L645) | 645 |
| `shader:compute` | [MiniEngine/Model/Shaders/VSM/VsmEvictionSort.slang](file:///C:/Nyx/MiniEngine/Model/Shaders/VSM/VsmEvictionSort.slang#L41) | 41 |
| `shader:compute` | [MiniEngine/Model/Shaders/VSM/VsmInstanceCull.slang](file:///C:/Nyx/MiniEngine/Model/Shaders/VSM/VsmInstanceCull.slang#L34) | 34 |
| `shader:compute` | [MiniEngine/Model/Shaders/VSM/VsmPageManagement.slang](file:///C:/Nyx/MiniEngine/Model/Shaders/VSM/VsmPageManagement.slang#L180) | 180 |
| `shader:compute` | [MiniEngine/Model/Shaders/VSM/VsmPageManagement.slang](file:///C:/Nyx/MiniEngine/Model/Shaders/VSM/VsmPageManagement.slang#L307) | 307 |
| `shader:compute` | [MiniEngine/Model/Shaders/VSM/VsmPageManagement.slang](file:///C:/Nyx/MiniEngine/Model/Shaders/VSM/VsmPageManagement.slang#L357) | 357 |
| `shader:compute` | [MiniEngine/Model/Shaders/VSM/VsmPageManagement.slang](file:///C:/Nyx/MiniEngine/Model/Shaders/VSM/VsmPageManagement.slang#L422) | 422 |
| `shader:compute` | [MiniEngine/Model/Shaders/VSM/VsmPageManagement.slang](file:///C:/Nyx/MiniEngine/Model/Shaders/VSM/VsmPageManagement.slang#L444) | 444 |
| `shader:amplification` | [MiniEngine/Model/Shaders/VSM/VsmRaster.slang](file:///C:/Nyx/MiniEngine/Model/Shaders/VSM/VsmRaster.slang#L78) | 78 |
| `shader:mesh` | [MiniEngine/Model/Shaders/VSM/VsmRaster.slang](file:///C:/Nyx/MiniEngine/Model/Shaders/VSM/VsmRaster.slang#L168) | 168 |
| `shader:fragment` | [MiniEngine/Model/Shaders/VSM/VsmRaster.slang](file:///C:/Nyx/MiniEngine/Model/Shaders/VSM/VsmRaster.slang#L273) | 273 |
| `shader:compute` | [MiniEngine/Model/Shaders/VSM/VsmResidency.slang](file:///C:/Nyx/MiniEngine/Model/Shaders/VSM/VsmResidency.slang#L20) | 20 |
| `shader:compute` | [MiniEngine/Model/Shaders/VSM/VsmResidency.slang](file:///C:/Nyx/MiniEngine/Model/Shaders/VSM/VsmResidency.slang#L34) | 34 |
