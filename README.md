<div align="center">

# Nyx

**A modern DirectX 12 renderer exploring Nanite-style virtualized geometry, hardware virtual texturing, and cached virtual shadow maps at multi-billion-triangle scale.**

[![DirectX 12](https://img.shields.io/badge/DirectX-12%20SM%206.6-107C10?logo=windows)](MiniEngine/Core/packages.config)
[![C++20](https://img.shields.io/badge/C%2B%2B-20-00599C?logo=cplusplus)](Nyx.sln)
[![Slang](https://img.shields.io/badge/Shaders-Slang%20%2B%20DXC-blueviolet)](MiniEngine/ThirdParty/Slang/NyxSlangSdk.props)
[![DLSS](https://img.shields.io/badge/Upscaling-DLSS%20%2F%20DLAA-76B900?logo=nvidia)](docs/Usage.md#controls--runtime-ui)
[![License: MIT](https://img.shields.io/badge/License-MIT-blue.svg)](LICENSE)

[▶ Watch Demo](https://youtu.be/qEDjjx6uO6U) · [⬇ Latest Release](https://github.com/moonlovelj/Nyx/releases/latest) · [Showcase](#showcase) · [Pipeline](#pipeline-overview) · [Quick Start](#quick-start) · [Architecture](docs/Architecture.md)

<br>

<a href="https://youtu.be/qEDjjx6uO6U">
  <img src="Images/Zorah/Lit.avif" alt="NVIDIA Zorah Textured rendered in Nyx at 4K" width="100%">
</a>

<sub>
<b>NVIDIA Zorah (Textured)</b> — <b>3.31B unique / 18.93B instanced triangles</b> · <b>4,418 textures</b> · <b>130.7 GiB</b> streamed on demand in <b>~7.8 GB VRAM</b> at <b>40–60 FPS (up to 80 FPS, 4K DLSS Quality, HDR10)</b>.<br>
Captured on Intel Core i7-14700KF · 48 GB RAM · NVIDIA GeForce RTX 4070 Ti SUPER (16 GB) · <a href="Images/Zorah/Lit.avif">View 4K AVIF</a> · <a href="https://youtu.be/qEDjjx6uO6U">Watch on YouTube</a>
</sub>

</div>

---

## Highlights

| Subsystem | Key Capabilities |
| --- | --- |
| **Virtualized Geometry** | Continuous meshlet LOD DAG/BVH · 2-pass HZB culling & 64-bit atomic VisBuffer · `COMPRESSED1` positions & packed attributes · 256 KiB LZ4 pages / 32 MiB chunks with GPU relocation |
| **Virtual Texturing** | LZ4-compressed `.nyxvt` (BC6H/BC7) · D3D12 Tiled Resources + Sampler Feedback · 64 KiB tiles / 64 MiB heaps · Zero-alloc I/O & two-frame `CopyTiles` compaction |
| **Virtual Shadow Maps** | 16-level 16K² directional clipmaps · 8192×4096 physical pool (2,048 pages) · GPU LRU cache & dynamic invalidation · VG/VT streaming-aware refresh · Directional SMRT |
| **Modern DX12 Pipeline** | Compact **96 bpp G-Buffer** · Runtime **Slang + DXC** (SM 6.6) · **D3D12MA** pooled VRAM & shared VG/VT pressure control · XeGTAO & HDRI IBL · DLSS/DLAA · GT7 HDR |

---

## Showcase

*All screenshots below are UI-free **4K 10-bit HDR10 (Rec.2020 PQ) AVIF** captures taken after streaming stabilizes (`IO = 0`, `LOD 1.00x`, `Mip +0.00`).*

### NVIDIA Zorah (Textured) — 18.93 Billion Instanced Triangles

| Unique Triangles | Instanced Triangles | Materials / Textures | Streamed Disk Cache (`.mini` + `.nyxvt`) | 4K Runtime (RTX 4070 Ti SUPER) |
| ---: | ---: | ---: | ---: | ---: |
| **3,310,614,344** | **18,930,392,835** | **1,514** / **4,418** | **130.7 GiB** (`71.9 GiB` + `58.8 GiB`) | **40–60 FPS** (up to 80) · **5.9–10.0 GB VRAM** |

▶ **Walkthroughs:** [Zorah Textured (YouTube)](https://youtu.be/qEDjjx6uO6U) · [Zorah Untextured — 1.63B Unique / 18.94B Instanced Tris, 90–110 FPS, ~3 GB VRAM (YouTube)](https://youtu.be/Dmw5AwuPuoE)  
⬇ **Scenes:** [Zorah Textured (v1)](https://developer.download.nvidia.com/ProGraphics/nvpro-samples/zorah_textured_public.v1.7z) · [Zorah Untextured (v2)](https://developer.download.nvidia.com/ProGraphics/nvpro-samples/zorah_main_public.v2.gltf.7z) · [NVIDIA Upstream Index](https://github.com/nvpro-samples/vk_lod_clusters/blob/main/docs/scenes.md#zorah-demo-scene) · **[Setup Guide](docs/Usage.md#preparing-nvidia-zorah-scenes)**

*Six visualization modes captured from the exact same pixel-locked 4K camera:*

<a href="Images/Zorah/Zorah_Merge.avif">
  <img src="Images/Zorah/Zorah_Merge_Compress.avif" alt="Six pixel-locked 4K views of Zorah Textured: Lit, Meshlet LOD, Meshlet ID, Triangle, VSM Clipmap Level, and VSM Page Cache" width="100%">
</a>

<p align="center">
  <b>4K Views:</b>
  <a href="Images/Zorah/Lit.avif">Lit</a> ·
  <a href="Images/Zorah/LOD.avif">Meshlet LOD</a> ·
  <a href="Images/Zorah/Meshlet.avif">Meshlet ID</a> ·
  <a href="Images/Zorah/Triangle.avif">Triangle</a> ·
  <a href="Images/Zorah/VSMClip.avif">VSM Clipmap</a> ·
  <a href="Images/Zorah/VSMPage.avif">VSM Page Cache</a> ·
  <a href="Images/Zorah/Zorah_Merge.avif"><b>Full 7680 × 2880 Mosaic</b></a>
</p>

<table>
  <tr>
    <td width="50%"><a href="Images/Zorah/1.avif"><img src="Images/Zorah/1.avif" alt="Zorah Textured: Grand courtyard, central fountain, and vaulted pavilion" width="100%"></a></td>
    <td width="50%"><a href="Images/Zorah/2.avif"><img src="Images/Zorah/2.avif" alt="Zorah Textured: Palace guard, soaring kites, fountain, and gilded dome" width="100%"></a></td>
  </tr>
</table>

<details>
<summary><b>More Zorah Textured views (3 additional captures)</b></summary>
<br>
<table>
  <tr>
    <td width="33%"><a href="Images/Zorah/3.avif"><img src="Images/Zorah/3.avif" alt="Zorah Textured: Sunken garden and sculpted marble colonnades" width="100%"></a></td>
    <td width="33%"><a href="Images/Zorah/4.avif"><img src="Images/Zorah/4.avif" alt="Zorah Textured: Coffered gilded ceiling dome interior" width="100%"></a></td>
    <td width="33%"><a href="Images/Zorah/5.avif"><img src="Images/Zorah/5.avif" alt="Zorah Textured: Gilded bronze palace portal and sculptural micro-relief" width="100%"></a></td>
  </tr>
</table>
</details>

---

### Amazon Lumberyard Bistro — Virtual Texturing, GT7 HDR & VSM

| Unique / Instanced Triangles | Materials / Textures | Streamed Disk Cache | 4K Runtime (RTX 4070 Ti SUPER) |
| ---: | ---: | ---: | ---: |
| **1.75M** / **4.21M** | **254** / **573** | **1.43 GiB** (`55.6 MiB` `.mini` + `1.37 GiB` `.nyxvt`) | **90–110 FPS** · **~2.3 GB VRAM** |

▶ **Walkthrough:** [Watch Bistro on YouTube](https://youtu.be/uQAsROciOqk)

<a href="Images/Bistro/main.avif">
  <img src="Images/Bistro/main.avif" alt="Bistro rendered in Nyx at 4K: Le Petit Coin frontage, Vespa, and sunlit Parisian street" width="100%">
</a>

<table>
  <tr>
    <td width="50%"><a href="Images/Bistro/1.avif"><img src="Images/Bistro/1.avif" alt="Bistro: Elevated corner overview of Le Petit Coin and cobblestone square" width="100%"></a></td>
    <td width="50%"><a href="Images/Bistro/3.avif"><img src="Images/Bistro/3.avif" alt="Bistro: Parisian boulevard looking through the stone archway toward the roundabout" width="100%"></a></td>
  </tr>
</table>

<details>
<summary><b>More Bistro views (3 additional captures)</b></summary>
<br>
<table>
  <tr>
    <td width="33%"><a href="Images/Bistro/2.avif"><img src="Images/Bistro/2.avif" alt="Bistro: Close-up of Vespa, chalkboard menu, and cafe doorway" width="100%"></a></td>
    <td width="33%"><a href="Images/Bistro/4.avif"><img src="Images/Bistro/4.avif" alt="Bistro: Roundabout courtyard and sunlit Linden tree" width="100%"></a></td>
    <td width="33%"><a href="Images/Bistro/5.avif"><img src="Images/Bistro/5.avif" alt="Bistro: Side-street terrace tables and cafe awnings" width="100%"></a></td>
  </tr>
</table>
</details>

---

## Pipeline Overview

```mermaid
flowchart LR
    VIS["2-Pass HZB Visibility<br/>DAG Cull · Alpha-Test · VisBuffer"]

    VIS --> GBUF["VisBuffer Resolve<br/>96 bpp G-Buffer"]
    VIS --> VSM["Directional VSM<br/>LRU · Alpha-Test · HZB Depth"]

    GBUF --> GTAO["XeGTAO<br/>Ambient Occlusion"]
    GTAO --> LIGHT["Deferred PBR Lighting<br/>SMRT · IBL · Skybox"]
    VSM ---> LIGHT

    LIGHT --> RECON["Motion Vectors<br/>DLSS / DLAA / TAA"]
    RECON --> POST["Auto-Exposure · Bloom<br/>GT7 Tone Map · HDR10"]

    VIS -.-> VT["VT Streaming (.nyxvt)<br/>Sampler Feedback · CopyTiles"]
    GBUF -.-> VT
    VSM -.-> VT

    VIS -.-> VG["VG Streaming (.mini)<br/>256 KiB LZ4 · Relocation"]
    VSM -.-> VG
```

Built on Microsoft MiniEngine (right-handed DX12) with runtime **Slang + DXC** shader compilation and reflection-driven binding.  
→ See **[Architecture & Technical Reference](docs/Architecture.md)** for `.mini`/`.nyxvt` formats, codecs, heap compaction, VRAM governance, and VSM refresh.

---

## Quick Start

### Prebuilt Release

Download the Windows x64 archive from [Releases](https://github.com/moonlovelj/Nyx/releases/latest), extract it, and run `LaunchBistro.cmd`.

### Build from Source

Requires Windows 10/11 (x64), Visual Studio 2022 (C++ desktop workload), Git LFS, and a DX12 Mesh Shader / SM 6.6 GPU. Slang and DXC are bundled offline.

```powershell
git lfs install
git clone --recurse-submodules https://github.com/moonlovelj/Nyx.git
cd Nyx
```

- **Visual Studio**: Open `Nyx.sln`, select **`Release | Windows`** (x64), and build **`SceneViewer`**.
- **CLI**: Run `nuget restore Nyx.sln`, then `msbuild Nyx.sln /t:SceneViewer /p:Configuration=Release /p:Platform=Windows /m`.

### Run Showcase Scenes

Place external scenes under `MiniEngine\SceneViewer\Assets\` (`SceneViewer` auto-detects `MiniEngine\SceneViewer\` as its resource root):

```powershell
# Bistro (included via submodule)
.\MiniEngine\Build\x64\Release\Output\SceneViewer\SceneViewer.exe -model Assets\bistro-metalrough\bistro_metalrough.gltf

# Zorah Untextured — 1.63B unique / 18.94B instanced tris
.\MiniEngine\Build\x64\Release\Output\SceneViewer\SceneViewer.exe -model Assets\zorah_main_public.v2.gltf\zorah_main_public.v2.gltf

# Zorah Textured — 3.31B unique / 18.93B instanced tris (requires one-time KTX2 -> DDS conversion)
.\MiniEngine\Build\x64\Release\Output\SceneViewer\SceneViewer.exe -model Assets\zorah_textured_public.v1\zorah_textured_public.v1.dds.gltf
```

**Controls:** `WASD / QE` + mouse to fly · `Left Shift` fine move · wheel speed · `Backspace` UI · hold `Alt` interact · `Esc` exit.  
→ See **[Build, Run & Usage Guide](docs/Usage.md)** for [Zorah setup & conversion](docs/Usage.md#preparing-nvidia-zorah-scenes), CLI flags, DLSS options, and repository layout.

---

## Acknowledgements

- **Scenes**: [NVIDIA Zorah](https://github.com/nvpro-samples/vk_lod_clusters/blob/main/docs/scenes.md#zorah-demo-scene) · [Bistro Metallic-Roughness](https://github.com/moonlovelj/bistro-metalrough) (based on Amazon Lumberyard Bistro)
- **Foundation & SDKs**: [Microsoft MiniEngine](https://github.com/microsoft/DirectX-Graphics-Samples/tree/master/MiniEngine) · [DirectX 12 Agility SDK](https://devblogs.microsoft.com/directx/gettingstarted-dx12agility/) · [Slang](https://github.com/shader-slang/slang) · [DXC](https://github.com/microsoft/DirectXShaderCompiler) · [NVIDIA DLSS SDK](https://github.com/NVIDIA/DLSS) · [PIX Event Runtime](https://devblogs.microsoft.com/pix/winpixeventruntime/)
- **Libraries**: [D3D12 Memory Allocator](https://github.com/GPUOpen-LibrariesAndSDKs/D3D12MemoryAllocator) · [meshoptimizer](https://github.com/zeux/meshoptimizer) · [DirectXTex](https://github.com/microsoft/DirectXTex) · [DirectXMesh](https://github.com/microsoft/DirectXMesh) · [DirectXMath](https://github.com/microsoft/DirectXMath) · [lz4](https://github.com/lz4/lz4) · [cgltf](https://github.com/jkuhlmann/cgltf) · [Dear ImGui](https://github.com/ocornut/imgui) · [Intel XeGTAO](https://github.com/GameTechDev/XeGTAO) · [Intel TAA](https://github.com/GameTechDev/TAA)
- **Research & Inspiration**: [Unreal Engine Nanite (SIGGRAPH 2021)](https://advances.realtimerendering.com/s2021/Karis_Nanite_SIGGRAPH_Advances_2021_final.pdf) · GT7 Tone Mapping (Polyphony Digital, SIGGRAPH 2025) · [vk_lod_clusters](https://github.com/nvpro-samples/vk_lod_clusters) · [nanite-webgpu](https://github.com/Scthe/nanite-webgpu)

## License

Nyx source code is licensed under the **MIT License** ([LICENSE](LICENSE)). Third-party components retain their original licenses ([THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md)). Scene assets may carry separate licenses and redistribution terms.

---

## Toaster Mode (SM 6.2 Compatibility & Windows ARM64)

In addition to the flagship SM 6.6 desktop pipeline above, Nyx includes a capability-tiered **Toaster Mode** designed for low-power GPUs and **Windows ARM64** devices (UMA / TBDR architectures such as Qualcomm Adreno 8cx Gen 3). At startup, `DeviceCaps::ProbeDeviceCaps` selects one of three `FeatureTier` profiles automatically:

- **`Full` (SM 6.6)**: Mesh Shaders, 64-bit atomics, hardware Tiled Resources & Sampler Feedback, VSM, runtime Slang + DXC, and DLSS/DLAA.
- **`Compatibility` (SM 6.2 — Toaster Runtime)**: Precompiled DXIL shader archive, unbounded descriptor tables, BFS compute culling, vertex-pulling 32-bit VisBuffer with hardware depth, CSM dynamic-only shadows, software-paged Virtual Lightmaps (VLM), SH9 irradiance probe grid, and spatial upscaling.
- **`Baker` (Headless Offline)**: Windowless D3D12 compute/device initialization for `NyxBakerCLI` offline lighting, probe, and texture baking.

### Full (SM 6.6) vs. Toaster (SM 6.2)

| Subsystem | Full (`SM 6.6`) | Toaster / Compatibility (`SM 6.2`) |
| --- | --- | --- |
| **Shader Backend** | Runtime Slang + DXC | Precompiled DXIL archive (`Shaders_sm62.nyxshdr`, 17 permutations) |
| **Geometry Culling** | Persistent-thread DAG cull (`TaskQueue`) | `BfsIndirectDagCuller` with in-place Opaque / Alpha-Test partition |
| **VisBuffer & Depth** | Mesh Shader + 64-bit atomic VisBuffer + `ExportDepth` | `VertexPullingVisRasterizer` (`R32_UINT` + hardware depth; zero-discard Opaque Early-Z/LRZ + Alpha-Test/Two-Sided pass) |
| **Shadows** | 16-level Virtual Shadow Maps (VSM) | `CsmShadowBackend` (2×1024 dynamic-caster CSM; skipped on static `Hybrid`/`Baked` scenes) |
| **Global Illumination** | Real-time IBL + XeGTAO | Three-mode `LightingPolicy`: **`Baked`** / **`Hybrid`** / **`DynamicFallback`** validated by `SceneManifest` hashes & sun params |
| **Baked VLM & Probes** | — | Lockstep BC6H/BC7 `.vlm.nyxvt` via `ToasterSoftwareVtSystem` (16×8 = 128-slot / 16 MiB pool, 4-frame LRU guard, trilinear mip blend) + scene-conforming SH9 probe grid & instanced `ProbeSphereDebug` |
| **Post & Upscaling** | Full-res post + DLSS / DLAA / TAA | Low-res pre-upscale `PostEffects` (5-octave bloom disabled) + `SpatialUpscalerBackend` (`R11G11B10_FLOAT`) |
| **Profiling** | `GpuTimeManager` | Non-blocking 6-slot timestamp ring buffer (`Release` GPU timing enabled) |

### Toaster Runtime Pipeline

```mermaid
flowchart LR
    BFS["BFS DAG Cull (SM 6.2)<br/>In-Place Opaque / Alpha Split"] --> VBUF["VertexPulling VisBuffer<br/>R32_UINT + HW Depth"]
    VBUF --> RES["ResolveVBufferToGBuffer<br/>96 bpp G-Buffer + LM UV"]
    RES --> CSM["CsmShadowBackend<br/>Dynamic Casters Only"]
    RES --> LIGHT["DeferredLighting<br/>Baked / Hybrid / Fallback"]
    CSM --> LIGHT
    VLM["VLM SW VT (.vlm.nyxvt)<br/>128-Slot Pool + Trilinear"] -.-> LIGHT
    SH9["SH9 Probe Grid (.probes.bin)<br/>Dynamic Object GI"] -.-> LIGHT
    LIGHT --> SKY["Skybox + SH9 Probe Spheres"]
    SKY --> POST["PostEffects (RenderRes)<br/>Tone Map + Fast Bloom"]
    POST --> UP["SpatialUpscalerBackend<br/>R11G11B10_FLOAT -> Output"]
```

---

## NyxBakerCLI (Headless Asset Cooking & Offline Baking)

`NyxBakerCLI` is the headless CLI tool for asset preprocessing, shader precompilation, and offline GI baking. It runs without a window, swap chain, or ImGui stack.

### Commands

| Command | Mode | Purpose & Outputs |
| --- | --- | --- |
| `cook-mesh` | CPU-only (no D3D12 device) | Builds meshlet/LOD DAG with LZ4-compressed 256 KiB pages → `<scene>.mini` |
| `cook-vt` | CPU / headless D3D12 | Extracts scene textures (metadata-only, skips mesh build) and encodes chunked BC6H/BC7 tiles → `<scene>.nyxvt` |
| `cook-shaders` | Headless D3D12 (x64 Slang) | Compiles & exports all 17 SM 6.2 DXIL shader permutations → `Shaders_sm62.nyxshdr` |
| `bake-lighting` | Headless D3D12 / CPU fallback | Builds proxy 4-wide SAH BVH, traces multi-bounce VLM irradiance + soft sun visibility, denoises/dilates, prunes flat tiles, and writes `<scene>.vlm.nyxvt`, `<scene>.vlm.lut.bin`, and `<scene>.manifest.json` |
| `bake-probes` | Headless D3D12 / CPU fallback | Concentrates SH9 grid over walkable height band with 14-ray relocation/ground-snap/wall-clearance, traces sun shadow rays, writes `<scene>.probes.bin`, and updates `probeArchiveHash` in `<scene>.manifest.json` |

### Key Low-Memory & Reliability Features

- **On-Demand `EXT_meshopt_compression` Decoding**: `glTF::GltfAsset::ScopedMeshoptGuard` decodes compressed mesh buffer views per-mesh with thread-safe reference counting and releases heap memory immediately after copy, allowing 30+ GiB compressed scenes (such as Zorah) to cook on 16 GB RAM hosts (`ParallelCompileMeshes` caps worker count to `4` for scenes with `> 1,000` unique meshes).
- **Fast Metadata-Only `cook-vt`**: Loads glTF JSON with `loadBuffers = false` via `Renderer::ExtractGltfTextures`, avoiding mapping/building multi-gigabyte mesh buffers during texture cooking.
- **Chunked GPU Compression & CPU Fallback**: `--gpu-chunk <128..1024>` splits large textures into TDR-safe tiles for GPU BC6H/BC7 encoding, with automatic fallback to multi-threaded DirectXTex CPU encoding (`--encoder cpu`).
- **Live Unbuffered Logging & Progress**: Unbuffered stdout, TTY/log dual-mode `ProgressReporter`, and top-level exception diagnostics.

### CLI Option Reference

```text
NyxBakerCLI cook-mesh       --input <scene.gltf> [--output <scene.mini>] [--force]
NyxBakerCLI cook-vt         --input <scene.gltf> [--output <scene.nyxvt>] [--force]
                            [--encoder <auto|gpu|cpu>] [--bc-quality <fast|default|high>] [--gpu-chunk <N>]
NyxBakerCLI cook-shaders    [--output <Shaders_sm62.nyxshdr>] [--warp]
NyxBakerCLI bake-lighting   --input <scene.gltf> [--output <scene.vlm.nyxvt>] [--probe-only] [--warp] [--verify-runtime]
                            [--atlas-res <N>] [--spp <N>] [--bounces <N>] [--max-proxy-tris <N>]
                            [--bc-quality <fast|default|high>] [--sun-azimuth <deg>] [--sun-elevation <deg>] [--sun-diameter <deg>]
NyxBakerCLI bake-probes     --input <scene.gltf> [--output <scene.probes.bin>] [--probe-only] [--warp] [--verify-runtime]
                            [--atlas-res <N>] [--probe-grid <N>] [--spp <N>] [--max-proxy-tris <N>]
                            [--sun-azimuth <deg>] [--sun-elevation <deg>]
```

---

## Low-Spec / Windows ARM64 Workflow

### 1. Build Binaries & Cook the SM 6.2 Shader Archive

`cook-shaders` requires the x64 `NyxBakerCLI` (runtime Slang is enabled only on x64). Run the steps sequentially from PowerShell (avoid passing `/p:PreferredToolArchitecture=arm64` to prevent `mspdb140.dll` version mismatches):

```powershell
# 1) Build x64 NyxBakerCLI (Release | Windows) for Slang shader cooking
& "C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\MSBuild\Current\Bin\arm64\MSBuild.exe" `
  .\MiniEngine\BakerCLI\NyxBakerCLI.vcxproj /p:Configuration=Release /p:Platform=x64 /p:BuildProjectReferences=false /m:1 /nr:false

# 2) Compile SM 6.2 shader archive (17 permutations) and copy to both ARM64 output dirs
.\MiniEngine\Build\x64\Release\Output\NyxBakerCLI\NyxBakerCLI.exe cook-shaders `
  --output .\MiniEngine\Build\ARM64\Release\Output\SceneViewer\Shaders_sm62.nyxshdr --warp
Copy-Item .\MiniEngine\Build\ARM64\Release\Output\SceneViewer\Shaders_sm62.nyxshdr `
  .\MiniEngine\Build\ARM64\Release\Output\NyxBakerCLI\Shaders_sm62.nyxshdr -Force

# 3) Build ARM64 Release targets (Core, Model, SceneViewer, NyxBakerCLI)
& "C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\MSBuild\Current\Bin\arm64\MSBuild.exe" `
  .\Nyx.sln /t:Core,Model,SceneViewer,NyxBakerCLI /p:Configuration=Release /p:Platform=ARM64 /m:1 /nr:false
```

### 2. Cook & Bake a Scene (Bistro Example)

Run stages in order so `manifest.json` keeps `miniAssetHash`, `vlmArchiveHash`, and `probeArchiveHash` synchronized:

```powershell
$Bistro = ".\MiniEngine\SceneViewer\Assets\bistro-metalrough\bistro_metalrough.gltf"
$Baker  = ".\MiniEngine\Build\ARM64\Release\Output\NyxBakerCLI\NyxBakerCLI.exe"

& $Baker cook-mesh     --input $Bistro
& $Baker cook-vt       --input $Bistro --encoder auto --bc-quality fast --gpu-chunk 512
& $Baker bake-lighting --input $Bistro --atlas-res 2048 --spp 16 --bounces 2 --verify-runtime
& $Baker bake-probes   --input $Bistro --atlas-res 2048 --probe-grid 16 --spp 32 --verify-runtime
```

### 3. Automated Zorah Pipeline (`Scripts/Process-Zorah.ps1`)

For large `EXT_meshopt_compression` scenes like NVIDIA Zorah (4,069 meshes / 4,418 textures), use the resumable PowerShell pipeline script [Scripts/Process-Zorah.ps1](Scripts/Process-Zorah.ps1):

```powershell
# Preview all commands, paths, and disk checks without running
.\Scripts\Process-Zorah.ps1 -DryRun -RunViewer

# Full resumable run (skips stages whose outputs already exist; logs to Zorah directory)
.\Scripts\Process-Zorah.ps1

# Re-bake lighting & probes only, then launch at ~960x540 -> 2560x1600 (Hybrid, VSync off)
.\Scripts\Process-Zorah.ps1 -SkipMesh -SkipVt -Force -RunViewer -LightingMode Hybrid -RenderScale 0.375 -Vsync 0

# Force CPU BC6H/BC7 texture encoding if needed
.\Scripts\Process-Zorah.ps1 -Encoder cpu
```

### 4. Launch `SceneViewer` in Toaster Mode

```powershell
# Hybrid (static baked VLM + dynamic CSM if dynamic casters exist), VSync off
.\MiniEngine\Build\ARM64\Release\Output\SceneViewer\SceneViewer.exe `
  -model .\MiniEngine\SceneViewer\Assets\bistro-metalrough\bistro_metalrough.gltf `
  -instances 1 -prebuiltOnly 1 -lightingMode Hybrid -vsync 0

# Lower internal render scale (~896x560 -> 2560x1600) or 60-frame profiling smoke run
.\MiniEngine\Build\ARM64\Release\Output\SceneViewer\SceneViewer.exe `
  -model .\MiniEngine\SceneViewer\Assets\bistro-metalrough\bistro_metalrough.gltf `
  -instances 1 -prebuiltOnly 1 -lightingMode Hybrid -renderScale 0.35 -vsync 0 -smokeFrames 60

# Pure static Baked mode
.\MiniEngine\Build\ARM64\Release\Output\SceneViewer\SceneViewer.exe `
  -model .\MiniEngine\SceneViewer\Assets\bistro-metalrough\bistro_metalrough.gltf `
  -instances 1 -prebuiltOnly 1 -lightingMode Baked -vsync 1
```

**Toaster CLI Flags & Resolution Controls**
- `-prebuiltOnly 1`: Require pre-cooked `.mini` / `.nyxvt` / baked GI archives (no runtime glTF cooking).
- `-lightingMode <Baked|Hybrid|DynamicFallback>`: Request GI mode (auto-falls back to `DynamicFallback` if `manifest.json` is missing, asset hash diverges, or sun direction changes).
- `-renderScale <0.25..1.0>`: Internal render resolution multiplier for `SpatialUpscalerBackend` (default `0.45`; clamped to `720p` height when `<= 0.50`). Also adjustable live via `Backspace` → `Graphics / Toaster Render Scale`.
- `-vsync <0|1>`: Toggle SwapChain VSync at startup.
- `-smokeFrames <N>`: Run `N` frames, print summary + depth-3 CPU/GPU profiler tree, and exit.
- **Window / Output Resolution**: Press `Backspace` → `Graphics / Display / Display Resolution` (`1280x720` .. `3840x2160` / `Monitor Native`), or resize the window edge directly.

### 5. Runtime Debug Hotkeys

| Key | Action |
| --- | --- |
| `[` / `]` | Cycle `ViewMode` (`Lit`, `MeshletLOD`, `MeshletID`, `Triangle`, `MeshID`, `InstanceID`, `MaterialID`, `CSMShadow`, `VLM_Irradiance`, `VLM_StaticSunVis`, `SH9_Probes`, `VLM_PageTable`) |
| `0` | Reset view to `Lit (0)` |
| `F5` | Cycle `LightingMode` (`Baked` / `Hybrid` / `DynamicFallback`) |
| `F6` | Toggle instanced SH9 probe sphere visualization |
| `F7` | Toggle Profiler panel (CPU/GPU ms per pass) |
| `Backspace` | Toggle Engine Tuning menu (display resolution, render scale, lighting vars) |

*(Note: lighting/GI debug views `10..14` remain at internal render resolution instead of reallocating native-resolution targets.)*

### Related Toaster Documentation

- [docs/NyxToasterArchitectureAndWorkflow.md](docs/NyxToasterArchitectureAndWorkflow.md) — Detailed UML diagrams, architecture decisions, and end-to-end workflow
- [docs/ToasterArchitectureUML.md](docs/ToasterArchitectureUML.md) — Target Toaster architecture UML specification
- [docs/UmlCodeAuditReport.md](docs/UmlCodeAuditReport.md) — Automated bidirectional UML ↔ code invariant audit (`python Scripts/uml_sync.py verify --phase P2`)
- [Scripts/Process-Zorah.ps1](Scripts/Process-Zorah.ps1) — Automated Zorah cooking/baking/launch script
