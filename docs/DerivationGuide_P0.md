# Code Derivation & Modification Guide (Scope: `P0`)

> Derived from [toaster_architecture_spec.json](file:///C:/Nyx/docs/toaster_architecture_spec.json)

## `SceneViewer` (`modified`, Phase `P0`)

- **Notes**: Add -prebuiltOnly and -lightingMode CLI/UI switches; verify SceneManifest against sun/asset hashes.
- **Target Files**: `MiniEngine/SceneViewer/Main.cpp`
- **Live Codebase Anchors & Action Items**:
  - Anchor `class SceneViewer` at [MiniEngine/SceneViewer/Main.cpp:136](file:///C:/Nyx/MiniEngine/SceneViewer/Main.cpp#L136): `class SceneViewer : public GameCore::IGameApp`
  - Anchor `SceneViewer::Startup` at [MiniEngine/SceneViewer/Main.cpp:627](file:///C:/Nyx/MiniEngine/SceneViewer/Main.cpp#L627): `void SceneViewer::Startup( void )`
  - Anchor `SceneViewer::RenderScene` at [MiniEngine/SceneViewer/Main.cpp:810](file:///C:/Nyx/MiniEngine/SceneViewer/Main.cpp#L810): `void SceneViewer::RenderScene( void )`
  - Anchor `SceneViewer::ReloadModel` at [MiniEngine/SceneViewer/Main.cpp:525](file:///C:/Nyx/MiniEngine/SceneViewer/Main.cpp#L525): `void SceneViewer::ReloadModel(const std::wstring& filePath, bool useOrbit, uint32_t instan`

## `NyxBakerCLI` (`new`, Phase `P0`)

- **Notes**: Standalone console executable (/SUBSYSTEM:CONSOLE) for x64 & ARM64; cook-mesh creates zero D3D12 device; GPU bake uses InitializeHeadless().
- **Target Files**: `MiniEngine/BakerCLI/Main.cpp`
- **Derived C++20 Stub Preview**:
```cpp
#pragma once
// @uml-node: NyxBakerCLI
// @uml-phase: P0
// @uml-status: new
// Notes: Standalone console executable (/SUBSYSTEM:CONSOLE) for x64 & ARM64; cook-mesh creates zero D3D12 device; GPU bake uses InitializeHeadless().

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace NyxApp
{
    class NyxBakerCLI
    {
    public:
        int RunCookMesh(/* TODO: type */ int args);
        int RunCookVt(/* TODO: type */ int args);
        int RunBakeLighting(/* TODO: type */ int args);
        int RunBakeProbes(/* TODO: type */ int args);

    private:
        DeviceCaps m_Caps{};
        bool m_UseCpuOnly{};
    };
} // namespace NyxApp
```

## `LegacyZlibDep` (`removed`, Phase `P0`)

- **Notes**: FileUtility.cpp commented out zlib.h long ago in favor of lz4. Remove dead NuGet/lib references instead of porting zlib to ARM64.
- **Target Files**: `MiniEngine/SceneViewer/packages.config`, `MiniEngine/SceneViewer/SceneViewer.vcxproj`, `MiniEngine/Tests/Tests.vcxproj`
- **Live Codebase Anchors & Action Items**:

## `GraphicsCore` (`modified`, Phase `P0`)

- **Notes**: Split InitializeHeadless() from Display, TemporalEffects, PostEffects, SSAO, XeGTAO, ParticleEffectManager, GameInput, and ImGuiManager.
- **Target Files**: `MiniEngine/Core/RHI/GraphicsCore.h`, `MiniEngine/Core/RHI/GraphicsCore.cpp`
- **Live Codebase Anchors & Action Items**:
  - Anchor `void Initialize` at [MiniEngine/Core/RHI/GraphicsCore.h:34](file:///C:/Nyx/MiniEngine/Core/RHI/GraphicsCore.h#L34): `void Initialize(bool RequireDXRSupport=false);`
  - Anchor `void Shutdown` at [MiniEngine/Core/RHI/GraphicsCore.h:36](file:///C:/Nyx/MiniEngine/Core/RHI/GraphicsCore.h#L36): `void Shutdown(void);`
  - Anchor `void Shutdown` at [MiniEngine/Core/RHI/GraphicsCore.h:37](file:///C:/Nyx/MiniEngine/Core/RHI/GraphicsCore.h#L37): `void ShutdownHeadless(void);`
  - Anchor `g_Device` at [MiniEngine/Core/RHI/GraphicsCore.h:76](file:///C:/Nyx/MiniEngine/Core/RHI/GraphicsCore.h#L76): `extern ID3D12Device2* g_Device;`
  - Anchor `g_Device` at [MiniEngine/Core/RHI/GraphicsCore.h:77](file:///C:/Nyx/MiniEngine/Core/RHI/GraphicsCore.h#L77): `extern DeviceCaps g_DeviceCaps;`
  - Anchor `QueryVideoMemoryInfo` at [MiniEngine/Core/RHI/GraphicsCore.h:53](file:///C:/Nyx/MiniEngine/Core/RHI/GraphicsCore.h#L53): `bool QueryVideoMemoryInfo(VideoMemoryInfo& info);`
  - Anchor `g_Device` at [MiniEngine/Core/RHI/GraphicsCore.cpp:61](file:///C:/Nyx/MiniEngine/Core/RHI/GraphicsCore.cpp#L61): `ID3D12Device2* g_Device = nullptr;`
  - Anchor `g_Device` at [MiniEngine/Core/RHI/GraphicsCore.cpp:62](file:///C:/Nyx/MiniEngine/Core/RHI/GraphicsCore.cpp#L62): `DeviceCaps g_DeviceCaps = {};`
  - Anchor `g_Device` at [MiniEngine/Core/RHI/GraphicsCore.cpp:67](file:///C:/Nyx/MiniEngine/Core/RHI/GraphicsCore.cpp#L67): `return g_DeviceCaps;`
  - Anchor `QueryVideoMemoryInfo` at [MiniEngine/Core/RHI/GraphicsCore.cpp:70](file:///C:/Nyx/MiniEngine/Core/RHI/GraphicsCore.cpp#L70): `bool QueryVideoMemoryInfo(VideoMemoryInfo& info)`
  - Anchor `QueryVideoMemoryInfo` at [MiniEngine/Core/RHI/GraphicsCore.cpp:98](file:///C:/Nyx/MiniEngine/Core/RHI/GraphicsCore.cpp#L98): `const bool ok = QueryVideoMemoryInfo(info);`

## `DeviceCaps` (`new`, Phase `P0`)

- **Notes**: Unified GPU capability tiering {Full, Compatibility, Baker}; detects UMA via D3D12_FEATURE_ARCHITECTURE + IDXGIAdapter3::QueryVideoMemoryInfo.
- **Target Files**: `MiniEngine/Core/RHI/DeviceCaps.h`, `MiniEngine/Core/RHI/DeviceCaps.cpp`
- **Derived C++20 Stub Preview**:
```cpp
#pragma once
// @uml-node: DeviceCaps
// @uml-phase: P0
// @uml-status: new
// Notes: Unified GPU capability tiering {Full, Compatibility, Baker}; detects UMA via D3D12_FEATURE_ARCHITECTURE + IDXGIAdapter3::QueryVideoMemoryInfo.

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace Graphics
{
    struct DeviceCaps
    {
    public:
        DeviceCaps ProbeDeviceCaps(/* TODO: type */ int device, /* TODO: type */ int adapter);
        FeatureTier SelectFeatureTier(const DeviceCaps& caps);

    private:
        FeatureTier Tier{};
        D3D_SHADER_MODEL HighestShaderModel{};
        D3D12_RESOURCE_BINDING_TIER ResourceBindingTier{};
        D3D12_TILED_RESOURCES_TIER TiledResourcesTier{};
        D3D12_SAMPLER_FEEDBACK_TIER SamplerFeedbackTier{};
        bool MeshShaderSupported{};
        bool Int64AtomicSupported{};
        bool IsUMA{};
    };
} // namespace Graphics
```

## `SimdPlatform` (`new`, Phase `P0`)

- **Notes**: DirectXMath baseline for vector math + minimal portable primitives for x64 SSE/F16C and ARM64 NEON/<bit>.
- **Target Files**: `MiniEngine/Core/Math/SimdPlatform.h`
- **Derived C++20 Stub Preview**:
```cpp
#pragma once
// @uml-node: SimdPlatform
// @uml-phase: P0
// @uml-status: new
// Notes: DirectXMath baseline for vector math + minimal portable primitives for x64 SSE/F16C and ARM64 NEON/<bit>.

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace Graphics
{
    class SimdPlatform
    {
    public:
        void MemCopyNonTemporal(/* TODO: type */ int dst, /* TODO: type */ int src, /* TODO: type */ int size);
        uint16_t FloatToHalf(/* TODO: type */ int value);
        float HalfToFloat(/* TODO: type */ int value);
        size_t Crc32Hash(/* TODO: type */ int data, /* TODO: type */ int size, /* TODO: type */ int seed);
        uint32_t BitScanForward32(/* TODO: type */ int mask);
    };
} // namespace Graphics
```

## `IShaderBackend` (`interface`, Phase `P0`)

- **Notes**: Separates runtime Slang+DXC compilation from offline precompiled DXIL + serialized reflection loading.
- **Target Files**: `MiniEngine/Core/ShaderCompiler/IShaderBackend.h`
- **Derived C++20 Stub Preview**:
```cpp
#pragma once
// @uml-node: IShaderBackend
// @uml-phase: P0
// @uml-status: interface
// Notes: Separates runtime Slang+DXC compilation from offline precompiled DXIL + serialized reflection loading.

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace Graphics::Shaders
{
    class IShaderBackend
    {
    public:
        virtual ~IShaderBackend() = default;
        virtual std::shared_ptr<Program> BuildOrLoadProgram(const ProgramDesc& desc, std::string* outLog) = 0;
    };
} // namespace Graphics::Shaders
```

## `RuntimeSlangBackend` (`new`, Phase `P0`)

- **Notes**: Extracted from ProgramManager::BuildProgram; used on dev machines and offline shader cooking.
- **Target Files**: `MiniEngine/Core/ShaderCompiler/RuntimeSlangBackend.h`, `MiniEngine/Core/ShaderCompiler/RuntimeSlangBackend.cpp`
- **Derived C++20 Stub Preview**:
```cpp
#pragma once
// @uml-node: RuntimeSlangBackend
// @uml-phase: P0
// @uml-status: new
// Notes: Extracted from ProgramManager::BuildProgram; used on dev machines and offline shader cooking.

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "IShaderBackend.h"

namespace Graphics::Shaders
{
    class RuntimeSlangBackend : public IShaderBackend
    {
    public:
        virtual std::shared_ptr<Program> BuildOrLoadProgram(const ProgramDesc& desc, std::string* outLog) override;
        void ExportPermutationArchive(/* TODO: type */ int manifestPath);

    private:
        ComPtr<IGlobalSession> m_GlobalSession{};
    };
} // namespace Graphics::Shaders
```

## `PrecompiledDxilBackend` (`new`, Phase `P0`)

- **Notes**: Loads offline SM 6.2 DXIL + serialized ProgramReflection + RootSignature + permutation manifest; zero Slang/DXC runtime dependency on ARM64.
- **Target Files**: `MiniEngine/Core/ShaderCompiler/PrecompiledDxilBackend.h`, `MiniEngine/Core/ShaderCompiler/PrecompiledDxilBackend.cpp`
- **Derived C++20 Stub Preview**:
```cpp
#pragma once
// @uml-node: PrecompiledDxilBackend
// @uml-phase: P0
// @uml-status: new
// Notes: Loads offline SM 6.2 DXIL + serialized ProgramReflection + RootSignature + permutation manifest; zero Slang/DXC runtime dependency on ARM64.

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "IShaderBackend.h"

namespace Graphics::Shaders
{
    class PrecompiledDxilBackend : public IShaderBackend
    {
    public:
        virtual std::shared_ptr<Program> BuildOrLoadProgram(const ProgramDesc& desc, std::string* outLog) override;
        void DeserializeReflectionAndRootSig(/* TODO: type */ int entry);

    private:
        ShaderArchiveHeader m_ArchiveHeader{};
        std::unordered_map<std::string, DxilEntry> m_Entries{};
    };
} // namespace Graphics::Shaders
```

## `ProgramManager` (`modified`, Phase `P0`)

- **Notes**: Supports sm_6_2 profile, Unbounded Descriptor Tables (bypassing 32-slot DynamicDescriptorHeap bitmap), and permutation manifest validation.
- **Target Files**: `MiniEngine/Core/ShaderCompiler/ProgramManager.h`, `MiniEngine/Core/ShaderCompiler/ProgramManager.cpp`, `MiniEngine/Core/ShaderCompiler/ProgramDesc.h`
- **Live Codebase Anchors & Action Items**:
  - Anchor `class ProgramManager` at [MiniEngine/Core/ShaderCompiler/ProgramManager.h:20](file:///C:/Nyx/MiniEngine/Core/ShaderCompiler/ProgramManager.h#L20): `class ProgramManager`
  - Anchor `GetProgram` at [MiniEngine/Core/ShaderCompiler/ProgramManager.h:25](file:///C:/Nyx/MiniEngine/Core/ShaderCompiler/ProgramManager.h#L25): `std::shared_ptr<Program> GetProgram(const ProgramDesc& desc, std::string* outBuildLog = nu`
  - Anchor `BuildRootSignatureFromReflection` at [MiniEngine/Core/ShaderCompiler/ProgramManager.h:29](file:///C:/Nyx/MiniEngine/Core/ShaderCompiler/ProgramManager.h#L29): `static bool BuildRootSignatureFromReflection(`
  - Anchor `GetProgram` at [MiniEngine/Core/ShaderCompiler/ProgramManager.cpp:638](file:///C:/Nyx/MiniEngine/Core/ShaderCompiler/ProgramManager.cpp#L638): `std::shared_ptr<Program> ProgramManager::GetProgram(const ProgramDesc& desc, std::string* `
  - Anchor `BuildRootSignatureFromReflection` at [MiniEngine/Core/ShaderCompiler/ProgramManager.cpp:576](file:///C:/Nyx/MiniEngine/Core/ShaderCompiler/ProgramManager.cpp#L576): `bool ProgramManager::BuildRootSignatureFromReflection(`
  - Anchor `m_TargetProfile` at [MiniEngine/Core/ShaderCompiler/ProgramDesc.h:62](file:///C:/Nyx/MiniEngine/Core/ShaderCompiler/ProgramDesc.h#L62): `m_TargetProfile = profile;`
  - Anchor `m_TargetProfile` at [MiniEngine/Core/ShaderCompiler/ProgramDesc.h:180](file:///C:/Nyx/MiniEngine/Core/ShaderCompiler/ProgramDesc.h#L180): `const std::string& GetTargetProfile() const { return m_TargetProfile; }`
  - Anchor `m_TargetProfile` at [MiniEngine/Core/ShaderCompiler/ProgramDesc.h:233](file:///C:/Nyx/MiniEngine/Core/ShaderCompiler/ProgramDesc.h#L233): `return !m_SourceFile.empty() && !m_TargetProfile.empty() && !m_EntryPoints.empty();`
  - **TODO Add/Refactor** `BuildUnboundedTableRootSig` in [MiniEngine/Core/ShaderCompiler/ProgramDesc.h](file:///C:/Nyx/MiniEngine/Core/ShaderCompiler/ProgramDesc.h)
  - **TODO Add/Refactor** `SetShaderBackend` in [MiniEngine/Core/ShaderCompiler/ProgramDesc.h](file:///C:/Nyx/MiniEngine/Core/ShaderCompiler/ProgramDesc.h)

## `ProgramBinder` (`modified`, Phase `P0`)

- **Notes**: Decouple ProgramBinder.cpp from slang.h by introducing engine-owned ProgramScalarType; add reflection binary serialization.
- **Target Files**: `MiniEngine/Core/ShaderCompiler/ProgramBinder.h`, `MiniEngine/Core/ShaderCompiler/ProgramBinder.cpp`, `MiniEngine/Core/ShaderCompiler/ProgramReflection.h`
- **Live Codebase Anchors & Action Items**:
  - Anchor `class ProgramBinder` at [MiniEngine/Core/ShaderCompiler/ProgramBinder.h:18](file:///C:/Nyx/MiniEngine/Core/ShaderCompiler/ProgramBinder.h#L18): `class ProgramBinder;`
  - Anchor `class ProgramBinder` at [MiniEngine/Core/ShaderCompiler/ProgramBinder.h:68](file:///C:/Nyx/MiniEngine/Core/ShaderCompiler/ProgramBinder.h#L68): `friend class ProgramBinder;`
  - Anchor `class ProgramBinder` at [MiniEngine/Core/ShaderCompiler/ProgramBinder.h:83](file:///C:/Nyx/MiniEngine/Core/ShaderCompiler/ProgramBinder.h#L83): `class ProgramBinder`
  - Anchor `ProgramBindingKind` at [MiniEngine/Core/ShaderCompiler/ProgramBinder.h:143](file:///C:/Nyx/MiniEngine/Core/ShaderCompiler/ProgramBinder.h#L143): `ProgramBindingKind expectedKind,`
  - Anchor `ProgramBindingKind` at [MiniEngine/Core/ShaderCompiler/ProgramBinder.h:148](file:///C:/Nyx/MiniEngine/Core/ShaderCompiler/ProgramBinder.h#L148): `ProgramBindingKind expectedKind,`
  - Anchor `ProgramBindingKind` at [MiniEngine/Core/ShaderCompiler/ProgramBinder.h:154](file:///C:/Nyx/MiniEngine/Core/ShaderCompiler/ProgramBinder.h#L154): `ProgramBindingKind expectedKind) const;`
  - **TODO Add/Refactor** `ProgramScalarType` in [MiniEngine/Core/ShaderCompiler/ProgramBinder.h](file:///C:/Nyx/MiniEngine/Core/ShaderCompiler/ProgramBinder.h)
  - **TODO Add/Refactor** `SerializeReflection` in [MiniEngine/Core/ShaderCompiler/ProgramBinder.h](file:///C:/Nyx/MiniEngine/Core/ShaderCompiler/ProgramBinder.h)
  - **TODO Add/Refactor** `DeserializeReflection` in [MiniEngine/Core/ShaderCompiler/ProgramBinder.h](file:///C:/Nyx/MiniEngine/Core/ShaderCompiler/ProgramBinder.h)
  - Anchor `ProgramBindingKind` at [MiniEngine/Core/ShaderCompiler/ProgramBinder.cpp:20](file:///C:/Nyx/MiniEngine/Core/ShaderCompiler/ProgramBinder.cpp#L20): `const char* BindingKindToString(ProgramBindingKind kind)`
  - Anchor `ProgramBindingKind` at [MiniEngine/Core/ShaderCompiler/ProgramBinder.cpp:24](file:///C:/Nyx/MiniEngine/Core/ShaderCompiler/ProgramBinder.cpp#L24): `case ProgramBindingKind::ConstantBuffer: return "ConstantBuffer";`
  - Anchor `ProgramBindingKind` at [MiniEngine/Core/ShaderCompiler/ProgramBinder.cpp:25](file:///C:/Nyx/MiniEngine/Core/ShaderCompiler/ProgramBinder.cpp#L25): `case ProgramBindingKind::RootConstants: return "RootConstants";`
  - Anchor `class ProgramReflection` at [MiniEngine/Core/ShaderCompiler/ProgramReflection.h:131](file:///C:/Nyx/MiniEngine/Core/ShaderCompiler/ProgramReflection.h#L131): `class ProgramReflection`
  - Anchor `ProgramBindingKind` at [MiniEngine/Core/ShaderCompiler/ProgramReflection.h:23](file:///C:/Nyx/MiniEngine/Core/ShaderCompiler/ProgramReflection.h#L23): `enum class ProgramBindingKind : uint8_t`
  - Anchor `ProgramBindingKind` at [MiniEngine/Core/ShaderCompiler/ProgramReflection.h:58](file:///C:/Nyx/MiniEngine/Core/ShaderCompiler/ProgramReflection.h#L58): `ProgramBindingKind Kind = ProgramBindingKind::SRV;`
  - Anchor `ProgramBindingKind` at [MiniEngine/Core/ShaderCompiler/ProgramReflection.h:69](file:///C:/Nyx/MiniEngine/Core/ShaderCompiler/ProgramReflection.h#L69): `return Kind == ProgramBindingKind::SRV ||`

## `LightingPolicy` (`new`, Phase `P0`)

- **Notes**: LightingMode { Baked, Hybrid (default), DynamicFallback }; switches shader permutations/PSOs and handles automatic fallback on stale/missing bakes.
- **Target Files**: `MiniEngine/Model/Scene/LightingPolicy.h`, `MiniEngine/Model/Scene/LightingPolicy.cpp`
- **Derived C++20 Stub Preview**:
```cpp
#pragma once
// @uml-node: LightingPolicy
// @uml-phase: P0
// @uml-status: new
// Notes: LightingMode { Baked, Hybrid (default), DynamicFallback }; switches shader permutations/PSOs and handles automatic fallback on stale/missing bakes.

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace Renderer
{
    class LightingPolicy
    {
    public:
        LightingMode ResolveMode(const DeviceCaps& caps, const SceneManifest& manifest, const DirectionalSunParams& sunParams);
        void SetMode(/* TODO: type */ int mode);
        bool RequiresPsoRebuild();

    private:
        LightingMode Mode = Hybrid;
        bool EnableDynamicLocalLights{};
        bool EnableCharacterContactAO{};
        std::string FallbackReason{};
    };
} // namespace Renderer
```

## `SceneManifest` (`new`, Phase `P0`)

- **Notes**: Locks sun direction, angular diameter, color, and sun-to-sky ratio as bake inputs; mismatch triggers DynamicFallback or re-bake prompt.
- **Target Files**: `MiniEngine/Model/Scene/SceneManifest.h`, `MiniEngine/Model/Scene/SceneManifest.cpp`
- **Derived C++20 Stub Preview**:
```cpp
#pragma once
// @uml-node: SceneManifest
// @uml-phase: P0
// @uml-status: new
// Notes: Locks sun direction, angular diameter, color, and sun-to-sky ratio as bake inputs; mismatch triggers DynamicFallback or re-bake prompt.

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace Renderer
{
    struct SceneManifest
    {
    public:
        bool LoadFromJson(const std::string& path);
        bool SaveToJson(const std::string& path);
        bool ValidateAgainstScene(const DirectionalSunParams& sunParams, /* TODO: type */ int miniHash);

    private:
        uint64_t MiniAssetHash{};
        uint64_t VlmArchiveHash{};
        uint64_t ProbeArchiveHash{};
        Vector3 BakedSunDirection{};
        Vector3 BakedSunColor{};
        float BakedSunAngularDiameter{};
        float BakedSunToSkyRatio{};
        std::vector<uint8_t> StaticInstanceFlags{};
    };
} // namespace Renderer
```
