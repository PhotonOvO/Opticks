#pragma once
#include "../graph/PassGenerations.h"
#include "../graph/PassExecutor.h"
#include "RendererCapabilities.h"
#include "../features/Shadow/CSMShadowResources.h"
#include "../frame/FrameSubmission.h"

#if !defined(__ANDROID__)
namespace demo
{
	class ShadowDebug final : public IShadowDebug
	{
		const CSMShadowResources& gpu;

	public:
		explicit ShadowDebug(const CSMShadowResources& renderer) : gpu(renderer) {}

		const shaderio::ShadowUniforms* getShadowUniformsData() const override
		{ return gpu.getShadowUniformsData(); }

		uint32_t getCascadeResolution() const override
		{ return gpu.getCascadeResolution(); }
	};

	class SessionDebugResources final : public DebugResourceRegistry
	{
		SceneTargetAccess& device;
		RTHybridTelemetry& telemetry;
		const bool& hybrid;
		const PassGenerations& graph;
		uint64_t generation{};
		bool active{};

	public:
		SessionDebugResources(SceneTargetAccess& device, RTHybridTelemetry& telemetry, const bool& hybrid, const PassGenerations& graph)
			: device(device), telemetry(telemetry), hybrid(hybrid), graph(graph) {}

		void publish() noexcept { generation = graph.generation(); active = true; }
		void invalidate() noexcept { active = false; }

		bool supports(DebugResource resource) const noexcept override
        {
            if (!active || generation != graph.generation()) return false;
            return resource == DebugResource::outputLdr || resource == DebugResource::outputHdr
                || (resource == DebugResource::sharcPairs && hybrid);
        }

        bool readOutput(std::span<uint8_t> pixels) override
        {
            return supports(DebugResource::outputLdr) && !pixels.empty()
                && device.flushPendingOutputTextureDump(pixels);
        }

    private:
        bool writeResource(DebugResource resource, const char* path) override
		{
			if(!supports(resource) || !path || !*path)
				return false;
			switch(resource)
			{
			case DebugResource::outputLdr:
				device.requestOutputTextureDump(path);
				return device.flushPendingOutputTextureDump();
			case DebugResource::outputHdr:
				device.requestOutputTextureHdrDump(path);
				return device.flushPendingOutputTextureHdrDump();
			case DebugResource::sharcPairs:
				return hybrid && telemetry.writeSharcPairs(path);
			}
			return false;
		}
	};
}
#endif
