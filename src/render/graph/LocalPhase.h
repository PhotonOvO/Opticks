#pragma once
#include "Pass.h"

namespace demo
{
    // The enclosing scope owns encoder lifetime and the phase transition.
    struct LocalReadPhase : RenderPassNode
    {
        // The output load operation must be known before the geometry phase begins.
        virtual rhi::LoadOp localOutputLoadOp(const PassContext&) const { return rhi::LoadOp::clear; }
        virtual void recordLocal(const PassContext&, rhi::RenderEncoder&) const = 0;
    };

    struct LocalSurfacePhase : RenderPassNode
    {
        virtual void recordSurface(const PassContext&, const LocalReadPhase*) const = 0;
    };
}
