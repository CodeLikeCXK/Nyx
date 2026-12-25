#pragma once

#include "StaticHlodFormat.h"
#include "CommandContext.h"
#include "Renderer.h"

#include <cstdint>
#include <vector>

namespace StaticHlodRenderer
{
    struct RenderStats
    {
        uint32_t DrawnClusters = 0u;
        uint32_t ActiveClusters = 0u;
        uint32_t TotalClusters = 0u;
        uint32_t DrawnTriangles = 0u;
        uint32_t TotalVertices = 0u;
        uint32_t TotalIndices = 0u;
        bool Loaded = false;
    };

    void Initialize();
    bool UploadGeometry(
        const std::vector<Renderer::StaticHlodVertex>& vertices,
        const std::vector<uint32_t>& indices);
    void Unload();
    void Shutdown();

    void SetUseBindlessMaterials(bool enabled);
    void SetUseBindlessOrm(bool enabled);
    bool IsLoaded();
    // Returns true if at least 1 Static HLOD cluster was drawn into SceneDepth/GBuffer this frame.
    bool RenderToGBuffer(
        GraphicsContext& gfxContext,
        const Renderer::RenderView& view,
        const Renderer::FrameConstants& frame);
    RenderStats GetStats();
}
