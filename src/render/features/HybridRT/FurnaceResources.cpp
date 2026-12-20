#include "FurnaceResources.h"
#include "../../frame/FrameOperations.h"
#include "../../resources/UploadUtils.h"
#include "../../../core/logger.h"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace demo
{
	void FurnaceResources::shutdown(rhi::Device& device)
	{
		if (!envView.isNull()) device.destroyTextureView(envView);
		if (!envImage.isNull()) device.destroyTexture(envImage);
		if (!whiteInstanceBuffer.isNull()) device.destroyBuffer(whiteInstanceBuffer);
		if (!readbackBuffer.isNull()) device.destroyBuffer(readbackBuffer);
		if (!reflReadbackBuffer.isNull()) device.destroyBuffer(reflReadbackBuffer);
		if (!colorBuffer.isNull()) device.destroyBuffer(colorBuffer);
		*this = {};
	}

	bool IndirectLighting::isRTGIFurnaceEnabled() const
	{
		if (!m_data.m_useHybridGraph) return false;
		static const bool enabled = std::getenv("MGIP_RTGI_FURNACE") != nullptr;
		// Debug views 7/8 are the in-app white / coloured furnace inspections: they need the
		// uniform environment and the albedo override just like the headless furnace run.
		const int32_t view = getDDGIConfig().rtgiDebugView;
		return enabled || view == 7 || view == 8;
	}

	uint32_t IndirectLighting::getRTGIFurnaceAlbedoOverride() const
	{
		// 0 = use the real material albedo, 1 = force white, 2 = force strongly tinted.
		const char* value = std::getenv("MGIP_RTGI_FURNACE");
		if (value != nullptr && std::strcmp(value, "hitcolor") == 0)
		{
			return 2u;
		}
		// "hit" forces the white albedo; "hitgray" must keep the real material albedo (that is the
		// whole point of the grey run: verify that albedo actually reaches the bounce chain).
		if (value != nullptr && std::strcmp(value, "hit") == 0)
		{
			return 1u;
		}
		const int32_t view = getDDGIConfig().rtgiDebugView;
		if (view == 7)
		{
			return 1u;
		}
		if (view == 8)
		{
			return 2u;
		}
		return 0u;
	}

	bool IndirectLighting::isRTGIFurnaceHitMode() const
	{
		static const bool hit = [] {
			const char* value = std::getenv("MGIP_RTGI_FURNACE");
			return value != nullptr
				&& (std::strcmp(value, "hit") == 0 || std::strcmp(value, "hitgray") == 0
				    || std::strcmp(value, "hitcolor") == 0);
		}();
		return hit;
	}

	bool IndirectLighting::isRTGIFurnaceGrayAlbedo() const
	{
		static const bool gray = [] {
			const char* value = std::getenv("MGIP_RTGI_FURNACE");
			return value != nullptr && std::strcmp(value, "hitgray") == 0;
		}();
		return gray;
	}

	bool IndirectLighting::isRTGIFurnaceNormalMode() const
	{
		static const bool normal = [] {
			const char* value = std::getenv("MGIP_RTGI_FURNACE");
			return value != nullptr && std::strcmp(value, "normal") == 0;
		}();
		return normal;
	}

	rhi::BufferHandle IndirectLighting::getRTGIFurnaceWhiteInstanceBuffer()
	{
		if (!m_furnace.whiteInstanceBuffer.isNull())
		{
			return m_furnace.whiteInstanceBuffer;
		}
		// Match the real instance buffer's element count so CommittedInstanceID()
		// indexing bounds are identical; force every albedo to the furnace value
		// (white 1 for the energy check, gray 0.5 for the albedo-application diagnostic).
		size_t count = std::max<size_t>(m_rays ? m_rays->scene.rtgiInstanceCount : 0u, 64u);
		m_furnace.whiteInstanceBuffer = m_submission.getRHIDevice().createBuffer(rhi::BufferDesc{
			.size = sizeof(RTInstanceShading) * count,
			.usage = rhi::BufferUsageFlags::storage | rhi::BufferUsageFlags::shaderDeviceAddress,
			.memoryUsage = rhi::MemoryUsage::cpuToGpu,
			.allowGpuAddress = true,
			.debugName = "RTGI.FurnaceWhiteInstances",
		});
		void* mapped = m_submission.getRHIDevice().mapBuffer(m_furnace.whiteInstanceBuffer);
		if (mapped != nullptr)
		{
			auto* shading = static_cast<RTInstanceShading*>(mapped);
			const float albedo = isRTGIFurnaceGrayAlbedo() ? 0.5f : 1.0f;
			RTInstanceShading probe;
			probe.baseColor = glm::vec4(albedo, albedo, albedo, 1.0f);
			probe.material = glm::vec4(0.0f, 1.0f, 0.0f, 0.0f); // emissiveStrength 0
			probe.emissive = glm::vec4(0.0f);
			probe.geometry = glm::uvec4(0u, 0u, 48u, 0u); // flags 0 -> ray-normal fallback
			for (size_t i = 0; i < count; ++i)
			{
				shading[i] = probe;
			}
			m_submission.getRHIDevice().unmapBuffer(m_furnace.whiteInstanceBuffer);
		}
		return m_furnace.whiteInstanceBuffer;
	}

	rhi::TextureViewHandle IndirectLighting::getRTGIFurnaceEnvironmentView()
	{
		if (!m_furnace.envView.isNull())
		{
			return m_furnace.envView;
		}
		// Uniform white equirect environment (radiance = 1 in every direction). The
		// furnace is direction-independent, so a tiny clear-to-white texture suffices
		// and no staging upload is needed.
		m_furnace.envImage = m_submission.getRHIDevice().createTexture(rhi::TextureDesc{
			.dimension = rhi::TextureDimension::e2D,
			.format = rhi::TextureFormat::rgba16Sfloat,
			.usage = rhi::TextureUsageFlags::sampled | rhi::TextureUsageFlags::transferDst,
			.extent = {16u, 8u, 1},
			.mipLevels = 1,
			.arrayLayers = 1,
			.debugName = "RTGI.FurnaceEnv",
		});
		m_furnace.envView = m_submission.getRHIDevice().createTextureView(rhi::TextureViewCreateDesc{
			.image = m_furnace.envImage,
			.format = rhi::TextureFormat::rgba16Sfloat,
			.viewType = rhi::ImageViewType::e2D,
			.aspect = rhi::TextureAspect::color,
			.levelCount = 1,
			.layerCount = 1,
		});
		m_peerScene.executeUploadCommand([&](rhi::CommandBuffer& cmdBuffer)
		{
			const rhi::TextureSubresourceRange range{
				.aspect = rhi::TextureAspect::color,
				.baseMipLevel = 0,
				.levelCount = 1,
				.baseArrayLayer = 0,
				.layerCount = 1,
			};
			const rhi::TextureBarrier toClear{
				.texture = m_furnace.envImage,
				.before = rhi::ResourceState::Undefined,
				.after = rhi::ResourceState::General,
				.range = range,
			};
			cmdBuffer.resourceBarrier(std::span{&toClear, 1}, {});
			cmdBuffer.clearColorTexture(m_furnace.envImage, range,
			                            rhi::ClearColorValue{1.0f, 1.0f, 1.0f, 1.0f});
			const rhi::TextureBarrier toRead{
				.texture = m_furnace.envImage,
				.before = rhi::ResourceState::General,
				.after = rhi::ResourceState::ShaderRead,
				.range = range,
			};
			cmdBuffer.resourceBarrier(std::span{&toRead, 1}, {});
		});
		return m_furnace.envView;
	}

	void IndirectLighting::maybeRecordRTGIFurnaceReadback(rhi::CommandBuffer& cmd, uint64_t frameNumber)
	{
		if (!isRTGIFurnaceEnabled() || m_furnace.done || m_policy.targets.rtgiDiffuseRaw.isNull())
		{
			return;
		}
		const rhi::Extent2D extent = m_policy.targets.rtgiTraceExtent;
		if (extent.width == 0u || extent.height == 0u)
		{
			return;
		}
		// Record the copy once the automation camera has settled, then read it back
		// two frames later after a GPU idle (same contract as the DDGI trace probe).
		constexpr uint64_t kFurnaceReadbackFrame = 20u;
		if (m_furnace.pendingFrame == 0u)
		{
			if (frameNumber < kFurnaceReadbackFrame)
			{
				return;
			}
			if (m_furnace.readbackBuffer.isNull())
			{
				m_furnace.readbackBuffer = m_submission.getRHIDevice().createBuffer(rhi::BufferDesc{
					.size = uint64_t(extent.width) * extent.height * 8u,
					.usage = rhi::BufferUsageFlags::transferDst,
					.memoryUsage = rhi::MemoryUsage::gpuToCpu,
					.debugName = "RTGI.FurnaceReadback",
				});
			}
			if (m_furnace.readbackBuffer.isNull())
			{
				return;
			}
			cmd.barrier(rhi::StageFlags::compute, rhi::StageFlags::transfer,
			            rhi::HazardFlags::textureWrites);
			rhi::ComputeEncoder* copy = cmd.beginComputePass();
			rhi::BufferTextureCopyDesc copyDesc{};
			copyDesc.buffer = m_furnace.readbackBuffer;
			copyDesc.texture = m_policy.targets.rtgiDiffuseRaw;
			copyDesc.width = extent.width;
			copyDesc.height = extent.height;
			copy->copyTextureToBuffer(copyDesc);
			// Always read back the reflection target: normal mode confirms the kernel actually traces
			// (a >= 0), and the white furnace turns it into an exact check (traced radiance must be 1.0).
			if (!m_policy.targets.rtReflectionRaw.isNull())
			{
				if (m_furnace.reflReadbackBuffer.isNull())
				{
					m_furnace.reflReadbackBuffer = m_submission.getRHIDevice().createBuffer(rhi::BufferDesc{
						.size = uint64_t(extent.width) * extent.height * 8u,
						.usage = rhi::BufferUsageFlags::transferDst,
						.memoryUsage = rhi::MemoryUsage::gpuToCpu,
						.debugName = "RTGI.FurnaceReflReadback",
					});
				}
				if (!m_furnace.reflReadbackBuffer.isNull())
				{
					rhi::BufferTextureCopyDesc reflCopy{};
					reflCopy.buffer = m_furnace.reflReadbackBuffer;
					reflCopy.texture = m_policy.targets.rtReflectionRaw;
					reflCopy.width = extent.width;
					reflCopy.height = extent.height;
					copy->copyTextureToBuffer(reflCopy);
				}
			}
			// Snapshot the lit scene color (last completed light-pass output) so the
			// actual GI result can be inspected visually, not just via statistics.
			if (!m_data.m_frameTargets.surface.sceneColorHdrImage.isNull())
			{
				const rhi::Extent2D sceneExt = m_data.m_frameTargets.surface.sceneDepthExtent;
				if (m_furnace.colorBuffer.isNull())
				{
					m_furnace.colorBuffer = m_submission.getRHIDevice().createBuffer(rhi::BufferDesc{
						.size = uint64_t(sceneExt.width) * sceneExt.height * 8u,
						.usage = rhi::BufferUsageFlags::transferDst,
						.memoryUsage = rhi::MemoryUsage::gpuToCpu,
						.debugName = "RTGI.FurnaceColor",
					});
				}
				if (!m_furnace.colorBuffer.isNull())
				{
					rhi::BufferTextureCopyDesc colorCopy{};
					colorCopy.buffer = m_furnace.colorBuffer;
					colorCopy.texture = m_data.m_frameTargets.surface.sceneColorHdrImage;
					colorCopy.width = sceneExt.width;
					colorCopy.height = sceneExt.height;
					copy->copyTextureToBuffer(colorCopy);
				}
			}
			cmd.endEncoding();
			m_furnace.pendingFrame = frameNumber;
			LOGI("[RTGI-furnace] irradiance readback recorded at frame %llu (%ux%u)",
			     static_cast<unsigned long long>(frameNumber), extent.width, extent.height);
			return;
		}
		if (frameNumber < m_furnace.pendingFrame + 3u)
		{
			return;
		}
		m_submission.getRHIDevice().waitIdle();
		const auto* data = static_cast<const uint16_t*>(m_submission.getRHIDevice().mapBuffer(m_furnace.readbackBuffer));
		if (data == nullptr)
		{
			m_furnace.done = true;
			return;
		}
		const auto decodeHalf = [](uint16_t h) -> float {
			const uint32_t sign = (h >> 15) & 0x1u;
			const uint32_t exp = (h >> 10) & 0x1fu;
			const uint32_t mant = h & 0x3ffu;
			float value;
			if (exp == 0u) value = std::ldexp(static_cast<float>(mant), -24);
			else if (exp == 31u) value = mant != 0u ? NAN : INFINITY;
			else value = std::ldexp(static_cast<float>(mant + 1024u), static_cast<int>(exp) - 25);
			return sign != 0u ? -value : value;
		};
		// White furnace: uniform white sky (L=1), sun off, near-zero ray length so
		// every ray misses. The cosine-weighted estimator must then give E = PI*L = PI
		// on every shaded pixel (a=1). A missing/extra PI factor shows up as max E ~ 1
		// or ~ PI^2 instead of PI.
		const double kExpectedE = 3.14159265358979323846;
		const uint64_t texelCount = uint64_t(extent.width) * extent.height;
		uint64_t surfaceCount = 0u, nearPiCount = 0u, allZeroCount = 0u;
		double maxE = 0.0, sumE = 0.0, maxAlpha = 0.0;
		for (uint64_t i = 0; i < texelCount; ++i)
		{
			const float a = decodeHalf(data[i * 4u + 3u]);
			maxAlpha = std::max(maxAlpha, static_cast<double>(a));
			if (data[i * 4u + 0u] == 0u && data[i * 4u + 1u] == 0u
				&& data[i * 4u + 2u] == 0u && data[i * 4u + 3u] == 0u)
			{
				++allZeroCount;
			}
			if (!(a > 0.5f))
			{
				continue; // sky / unshaded pixel
			}
			const float r = decodeHalf(data[i * 4u + 0u]);
			const float g = decodeHalf(data[i * 4u + 1u]);
			const float b = decodeHalf(data[i * 4u + 2u]);
			const double e = std::max({static_cast<double>(r), static_cast<double>(g), static_cast<double>(b)});
			if (!std::isfinite(e))
			{
				continue;
			}
			++surfaceCount;
			sumE += e;
			maxE = std::max(maxE, e);
			if (std::abs(e - kExpectedE) <= 0.02 * kExpectedE)
			{
				++nearPiCount;
			}
		}
		const double meanE = surfaceCount != 0u ? sumE / static_cast<double>(surfaceCount) : 0.0;
		// An all-zero read can mean the copy's command buffer had not been
		// submitted/executed yet (render-thread overlap). Re-record and retry a few
		// times before concluding the dispatch itself produced nothing.
		if (surfaceCount == 0u && m_furnace.attempts < 2u)
		{
			++m_furnace.attempts;
			m_submission.getRHIDevice().unmapBuffer(m_furnace.readbackBuffer);
			m_furnace.pendingFrame = 0u;
			LOGI("[RTGI-furnace] empty readback, retry %u at next frame", m_furnace.attempts);
			return;
		}
		LOGI("[RTGI-furnace] diag texels=%llu allZero=%llu maxAlpha=%.3f first=(%.3f,%.3f,%.3f,%.3f)",
		     static_cast<unsigned long long>(texelCount), static_cast<unsigned long long>(allZeroCount),
		     maxAlpha,
		     decodeHalf(data[0]), decodeHalf(data[1]), decodeHalf(data[2]), decodeHalf(data[3]));
		const char* furnaceMode = isRTGIFurnaceNormalMode() ? "normal"
			: (isRTGIFurnaceGrayAlbedo() ? "hitgray"
				: (isRTGIFurnaceHitMode() ? "hit" : "miss"));
		// White furnace (miss / white-occluder hit): every shaded pixel must sit at
		// E=PI, so require both max and mean within tolerance. hitreal is a diagnostic:
		// real albedos < 1 must pull the mean below PI, proving rays hit and albedo is
		// applied (otherwise the white hit test could pass trivially via all-miss).
		const char* verdict;
		if (isRTGIFurnaceNormalMode())
		{
			verdict = surfaceCount != 0u ? "DIAG(normal)" : "DIAG-EMPTY";
		}
		else if (isRTGIFurnaceGrayAlbedo())
		{
			verdict = (surfaceCount != 0u && meanE < 0.98 * kExpectedE)
				? "DIAG-OK(albedo<1 applied)" : "DIAG-UNEXPECTED";
		}
		else
		{
			const bool pass = surfaceCount != 0u
				&& std::abs(maxE - kExpectedE) <= 0.02 * kExpectedE
				&& std::abs(meanE - kExpectedE) <= 0.02 * kExpectedE;
			verdict = pass ? "PASS" : "FAIL";
		}
		LOGI("[RTGI-furnace] mode=%s surface=%llu maxE=%.5f meanE=%.5f nearPI=%.2f%% expected=%.5f => %s",
		     furnaceMode,
		     static_cast<unsigned long long>(surfaceCount), maxE, meanE,
		     surfaceCount != 0u ? 100.0 * static_cast<double>(nearPiCount) / static_cast<double>(surfaceCount) : 0.0,
		     kExpectedE, verdict);
		m_submission.getRHIDevice().unmapBuffer(m_furnace.readbackBuffer);
		// Reflection sanity (normal mode): fraction of pixels actually traced (a >= 0)
		// vs fallback (a < 0), and mean traced radiance.
		if (!m_furnace.reflReadbackBuffer.isNull())
		{
			const auto* rdata = static_cast<const uint16_t*>(
				m_submission.getRHIDevice().mapBuffer(m_furnace.reflReadbackBuffer));
			if (rdata != nullptr)
			{
				uint64_t traced = 0u, fallback = 0u;
				double reflSum = 0.0;
				for (uint64_t i = 0; i < texelCount; ++i)
				{
					const float ra = decodeHalf(rdata[i * 4u + 3u]);
					if (ra < 0.0f)
					{
						++fallback;
						continue;
					}
					++traced;
					const float rr = decodeHalf(rdata[i * 4u + 0u]);
					const float rg = decodeHalf(rdata[i * 4u + 1u]);
					const float rb = decodeHalf(rdata[i * 4u + 2u]);
					reflSum += std::max({static_cast<double>(rr), static_cast<double>(rg),
					                     static_cast<double>(rb)});
				}
				const double meanRefl = traced != 0u ? reflSum / static_cast<double>(traced) : 0.0;
				// Analytic expectation: in a uniform furnace every surface emits E/PI = 1.0, so the
				// radiance along a traced specular ray is 1.0 for any material, roughness or camera.
				// This validates the specular lane directly, with no reference image and no
				// "reference minus variant" bookkeeping.
				// Informational in furnace mode: while the lane carried *unweighted* radiance its expected
				// value was exactly 1.0 (every surface emits E/PI = 1 in a uniform furnace) and the check
				// read 1.0000 on Steps 3 and 8, which is how "the lane's transport is right, the weight
				// is not" was established. The lane now carries the per-sample BRDF weight
				// F(VdotH)*G2/G1 of the *primary* surface, which is a property of the real G-Buffer
				// material and therefore not analytic in the furnace. The exact weight ground truth lives
				// in tools/rt_specular_weight_check.py (Monte-Carlo directional albedo).
				LOGI("[RTGI-furnace] reflection traced=%llu fallback=%llu meanTracedBRDFWeightedRadiance=%.4f",
				     static_cast<unsigned long long>(traced), static_cast<unsigned long long>(fallback),
				     meanRefl);
				m_submission.getRHIDevice().unmapBuffer(m_furnace.reflReadbackBuffer);
			}
		}
		// Write the lit scene color to a BMP (tonemapped) for visual inspection.
		if (!m_furnace.colorBuffer.isNull())
		{
			const auto* cdata = static_cast<const uint16_t*>(m_submission.getRHIDevice().mapBuffer(m_furnace.colorBuffer));
			const rhi::Extent2D sceneExt = m_data.m_frameTargets.surface.sceneDepthExtent;
			if (cdata != nullptr && sceneExt.width > 0u && sceneExt.height > 0u)
			{
				const uint32_t w = sceneExt.width, h = sceneExt.height;
				const uint32_t rowBytes = w * 3u;
				const uint32_t pad = (4u - (rowBytes % 4u)) % 4u;
				const uint32_t imgSize = (rowBytes + pad) * h;
				const uint32_t fileSize = 54u + imgSize;
				std::vector<uint8_t> bmp(fileSize, 0);
				auto put32 = [&](size_t off, uint32_t v) {
					bmp[off] = v & 0xFF; bmp[off + 1] = (v >> 8) & 0xFF;
					bmp[off + 2] = (v >> 16) & 0xFF; bmp[off + 3] = (v >> 24) & 0xFF; };
				auto put16 = [&](size_t off, uint16_t v) { bmp[off] = v & 0xFF; bmp[off + 1] = (v >> 8) & 0xFF; };
				bmp[0] = 'B'; bmp[1] = 'M';
				put32(2, fileSize); put32(10, 54);
				put32(14, 40); put32(18, w); put32(22, h); put16(26, 1); put16(28, 24); put32(34, imgSize);
				auto tm = [](float c) { c = std::max(c, 0.0f); c = c / (1.0f + c); return std::pow(c, 1.0f / 2.2f); };
				for (uint32_t y = 0; y < h; ++y)
				{
					const uint32_t srcY = h - 1u - y; // BMP is bottom-up
					uint8_t* row = bmp.data() + 54u + y * (rowBytes + pad);
					for (uint32_t x = 0; x < w; ++x)
					{
						const uint64_t idx = (uint64_t(srcY) * w + x) * 4u;
						row[x * 3 + 0] = uint8_t(std::min(255.0f, tm(decodeHalf(cdata[idx + 2])) * 255.0f));
						row[x * 3 + 1] = uint8_t(std::min(255.0f, tm(decodeHalf(cdata[idx + 1])) * 255.0f));
						row[x * 3 + 2] = uint8_t(std::min(255.0f, tm(decodeHalf(cdata[idx + 0])) * 255.0f));
					}
				}
				if (FILE* f = std::fopen("/tmp/rtgi_scene.bmp", "wb"))
				{
					std::fwrite(bmp.data(), 1, bmp.size(), f);
					std::fclose(f);
					LOGI("[RTGI-furnace] wrote /tmp/rtgi_scene.bmp (%ux%u)", w, h);
				}
				m_submission.getRHIDevice().unmapBuffer(m_furnace.colorBuffer);
			}
		}
		m_furnace.done = true;
	}

}
