#pragma once

class GraphicsContext;
class ComputeContext;
class ProgramBinder;

namespace Renderer
{
    class RenderView;
    struct FrameConstants;
    struct DirectionalSunParams;

    class IShadowBackend
    {
    public:
        virtual ~IShadowBackend() = default;

        virtual void PrepareShadowViews(
            GraphicsContext& ctx,
            const RenderView& view,
            const DirectionalSunParams& sun) = 0;

        virtual void RenderShadows(
            GraphicsContext& ctx,
            const FrameConstants& frame) = 0;

        virtual void BindSamplingResources(
            ComputeContext& ctx,
            ProgramBinder& binder) = 0;

        virtual const char* GetName() const = 0;
    };
}
