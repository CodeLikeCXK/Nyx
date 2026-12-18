#pragma once

#include <cstdint>

class CommandContext;
class Model;

namespace Graphics
{
    struct DeviceCaps;
}

namespace TextureStreaming
{
    class IVtSystem
    {
    public:
        virtual ~IVtSystem() = default;

        virtual void Initialize(const Model& model, const Graphics::DeviceCaps& caps) = 0;
        virtual void Shutdown() = 0;

        virtual bool BeginFeedbackCapture(CommandContext& ctx) = 0;
        virtual bool ResolveFeedbackAndStream(CommandContext& ctx) = 0;
        virtual bool MapLockstepTilePair(uint32_t pairId, uint32_t mip, uint32_t tileIdx) = 0;
        virtual const char* GetName() const = 0;
    };
}
