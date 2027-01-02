#pragma once

#include "../../rhi/RHITypes.h"

namespace demo
{
	// Only for unblended, depth-free fullscreen triangles that write every
	// channel without discarding. A skipped draw still needs the clear.
	[[nodiscard]] static constexpr rhi::LoadOp fullscreenColorLoad(bool willDraw)
	{
#ifdef MGIP_SKIP_FULLSCREEN_CLEARS
		return willDraw ? rhi::LoadOp::dontCare : rhi::LoadOp::clear;
#else
		(void)willDraw;
		return rhi::LoadOp::clear;
#endif
	}
}
