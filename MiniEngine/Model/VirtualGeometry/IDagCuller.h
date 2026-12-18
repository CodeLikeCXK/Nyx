#pragma once

#include <cstdint>

class GraphicsContext;

namespace Renderer
{
    class RenderView;
    struct FrameConstants;
    struct HZBResources;

    class IDagCuller
    {
    public:
        virtual ~IDagCuller() = default;

        virtual void CullScene(
            GraphicsContext& ctx,
            const RenderView& view,
            const FrameConstants& frame,
            const HZBResources* hzb,
            uint32_t passIdx) = 0;

        virtual const char* GetName() const = 0;
    };
}
