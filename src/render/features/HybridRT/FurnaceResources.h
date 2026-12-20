#pragma once
#include "../../../rhi/RHIDevice.h"

namespace demo
{
	struct FurnaceResources final
	{
		rhi::TextureHandle envImage{};
		rhi::TextureViewHandle envView{};
		rhi::BufferHandle whiteInstanceBuffer{};
		rhi::BufferHandle readbackBuffer{};
		rhi::BufferHandle reflReadbackBuffer{};
		rhi::BufferHandle colorBuffer{};
		uint64_t pendingFrame{0u};
		uint32_t attempts{0u};
		bool done{false};

		void shutdown(rhi::Device& device);
	};
}
