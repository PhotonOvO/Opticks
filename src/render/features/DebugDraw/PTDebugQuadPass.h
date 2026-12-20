#pragma once
#include "../../graph/Pass.h"
#include <array>
#include <functional>

namespace demo
{
	class PTDebugQuadPass final : public ComputePassNode
	{
	public:
		std::function<void(const PassContext&)> record;
		const char* getName() const override { return "PTDebugQuad"; }
		bool staticDependencies() const noexcept override { return true; }
		HandleSlice<PassResourceDependency> getDependencies() const override
		{
			static const std::array<PassResourceDependency, 4> dependencies = {
				PassResourceDependency::texture(kPassSceneDepthHandle, ResourceAccess::read,
				                                rhi::StageFlags::compute, rhi::HazardFlags::textureWrites, rhi::ResourceState::ShaderRead).required(),
				PassResourceDependency::texture(kPassGBuffer0Handle, ResourceAccess::read,
				                                rhi::StageFlags::compute, rhi::HazardFlags::textureWrites, rhi::ResourceState::ShaderRead).required(),
				PassResourceDependency::texture(kPassGBuffer1Handle, ResourceAccess::read,
				                                rhi::StageFlags::compute, rhi::HazardFlags::textureWrites, rhi::ResourceState::ShaderRead).required(),
				PassResourceDependency::texture(kPassVelocityHandle, ResourceAccess::read,
				                                rhi::StageFlags::compute, rhi::HazardFlags::textureWrites, rhi::ResourceState::ShaderRead).required(),
			};
			static const std::array<PassResourceDependency, 5> debug = {
				dependencies[0], dependencies[1], dependencies[2], dependencies[3],
				PassResourceDependency::texture(kPassSceneColorHdrHandle, ResourceAccess::read,
					rhi::StageFlags::compute, rhi::HazardFlags::textureWrites, rhi::ResourceState::ShaderRead).required()
			};
			return {debug.data(), static_cast<uint32_t>(debug.size())};
		}
		void execute(const PassContext& context) const override { record(context); }
	};
}
