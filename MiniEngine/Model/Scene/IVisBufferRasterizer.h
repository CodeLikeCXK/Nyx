#pragma once

#include <cstdint>

class GraphicsContext;

namespace Renderer
{
    class RenderView;
    struct FrameConstants;

    class IVisBufferRasterizer
    {
    public:
        virtual ~IVisBufferRasterizer() = default;

        virtual void RasterizeVisibility(
            GraphicsContext& ctx,
            const RenderView& view,
            const FrameConstants& frame,
            uint32_t passIdx) = 0;

        virtual bool UsesHardwareDepth() const = 0;
        virtual const char* GetName() const = 0;
    };
}
