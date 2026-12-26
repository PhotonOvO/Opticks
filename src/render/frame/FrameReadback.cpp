#include "FrameSubmission.h"
#include "FrameBufferWrites.h"
#include "../gpu_scene/SceneAssetResources.h"
#include "../../core/ProfilerMarkers.h"
#include "../resources/LinearExr.h"
#include "stb_image_write.h"
#include <filesystem>
#include <algorithm>
#include <cstring>
#include <cstdlib>
namespace demo {
using namespace frame_detail;
	void SceneTargetAccess::requestOutputTextureDump(const char* path)
	{
		m_pendingFrameDumpPath = path != nullptr ? path : "";
	}

	void SceneTargetAccess::requestOutputTextureHdrDump(const char* path)
	{
		m_pendingFrameHdrDumpPath = path != nullptr ? path : "";
	}

	bool SceneTargetAccess::flushPendingOutputTextureHdrDump()
	{
		if (m_pendingFrameHdrDumpPath.empty())
		{
			return false;
		}

		// Linear source: the scene colour the final pass samples, *before* the display transform.
		const rhi::TextureHandle image = getSceneColorHdrImage();
		const rhi::TextureFormat format = getSceneColorHdrFormat();
		const rhi::Extent2D extent = hdrExtent();
		if (image.isNull() || extent.width == 0u || extent.height == 0u)
		{
			LOGW("flushPendingOutputTextureHdrDump: scene colour image or extent unavailable");
			m_pendingFrameHdrDumpPath.clear();
			return false;
		}
		// Refuse anything but 16-bit float: writing half-decodable data from an 8-bit target would
		// silently produce a plausible-looking but wrong linear image.
		if (format != rhi::TextureFormat::rgba16Sfloat)
		{
			LOGW("flushPendingOutputTextureHdrDump: scene colour format is not rgba16Sfloat; "
			     "refusing to write a misleading linear dump");
			m_pendingFrameHdrDumpPath.clear();
			return false;
		}

		const uint32_t bytesPerPixel = 8u; // 4 channels x half
		const uint64_t rowPitch = static_cast<uint64_t>(extent.width) * bytesPerPixel;
		const uint64_t bufferBytes = rowPitch * extent.height;

		rhi::BufferHandle staging = m_runtime.device().createBuffer(rhi::BufferDesc{
			.size = bufferBytes,
			.usage = rhi::BufferUsageFlags::transferDst,
			.memoryUsage = rhi::MemoryUsage::gpuToCpu,
			.debugName = "dumpFrameHdrStaging",
		});
		if (staging.isNull())
		{
			LOGW("flushPendingOutputTextureHdrDump: staging buffer creation failed");
			m_pendingFrameHdrDumpPath.clear();
			return false;
		}

		const rhi::TextureSubresourceRange colorRange{
			.aspect = rhi::TextureAspect::color,
			.baseMipLevel = 0,
			.levelCount = 1,
			.baseArrayLayer = 0,
			.layerCount = 1,
		};
		const auto hdrToken = m_runtime.uploadManager.execute([&](rhi::CommandBuffer& cmd) {
			const std::array<rhi::TextureBarrier, 1> toTransferSrc{
				rhi::TextureBarrier{
					.texture = image,
					.before = rhi::ResourceState::ShaderRead,
					.after = rhi::ResourceState::TransferSrc,
					.range = colorRange,
				},
			};
			cmd.resourceBarrier(toTransferSrc, {});
			rhi::ComputeEncoder* copy = cmd.beginComputePass();
			copy->copyTextureToBuffer(rhi::BufferTextureCopyDesc{
				.buffer = staging,
				.bufferOffset = 0,
				.texture = image,
				.aspect = rhi::TextureAspect::color,
				.width = extent.width,
				.height = extent.height,
				.depth = 1u,
			});
			cmd.endEncoding();
			const std::array<rhi::TextureBarrier, 1> fromTransferSrc{
				rhi::TextureBarrier{
					.texture = image,
					.before = rhi::ResourceState::TransferSrc,
					.after = rhi::ResourceState::ShaderRead,
					.range = colorRange,
				},
			};
			cmd.resourceBarrier(fromTransferSrc, {});
		});

		m_runtime.frameScheduler.queue().wait(hdrToken);


		const rhi::Result<rhi::MappedBufferRange> mapped =
			m_runtime.device().mapBufferRange(staging, rhi::BufferMapDesc{
				.offset = 0,
				.size = bufferBytes,
				.mode = rhi::BufferMapMode::read,
				.invalidateBeforeRead = true,
			});

		bool written = false;
		if (mapped.succeeded())
		{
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

			const auto* half = static_cast<const uint16_t*>(mapped.value.data);
			// Check the original RGB16F before the exporter's finite-value fallback.
            bool valid = true;
            if (const char* strict = std::getenv("MGIP_STRICT_HDR"); strict && std::strcmp(strict, "1") == 0)
            {
                const size_t pixels = size_t(extent.width) * extent.height;
                for (size_t i = 0; i < pixels && valid; ++i)
                {
                    for (unsigned c = 0; c < 3; ++c)
                    {
                        if ((half[i * 4 + c] & 0x7c00u) != 0x7c00u) continue;
                        LOGW("Nonfinite HDR pixel (%u, %u), channel %u", unsigned(i % extent.width),
                             unsigned(i / extent.width), c);
                        valid = false;
                        break;
                    }
                }
            }
            std::FILE* file = valid ? std::fopen(m_pendingFrameHdrDumpPath.c_str(), "wb") : nullptr;
			if (file != nullptr)
			{
                if (m_pendingFrameHdrDumpPath.ends_with(".exr"))
                    written = writeLinearExr(file, extent.width, extent.height, half);
                else {
                // PFM, little-endian, rows bottom-up as the format requires.
				std::fprintf(file, "PF\n%u %u\n-1.0\n", extent.width, extent.height);
				std::vector<float> row(static_cast<size_t>(extent.width) * 3u);
				for (uint32_t y = 0; y < extent.height; ++y)
				{
					const uint32_t srcY = extent.height - 1u - y;
					for (uint32_t x = 0; x < extent.width; ++x)
					{
						const uint64_t src = (static_cast<uint64_t>(srcY) * extent.width + x) * 4u;
						const float r = decodeHalf(half[src + 0u]);
						const float g = decodeHalf(half[src + 1u]);
						const float b = decodeHalf(half[src + 2u]);
						row[x * 3u + 0u] = std::isfinite(r) ? r : 0.0f;
						row[x * 3u + 1u] = std::isfinite(g) ? g : 0.0f;
						row[x * 3u + 2u] = std::isfinite(b) ? b : 0.0f;
					}
					written = std::fwrite(row.data(), sizeof(float), row.size(), file) == row.size();
					if (!written)
					{
						break;
					}
				}
                }
                if (std::fclose(file) != 0) written = false;
            }
            m_runtime.device().unmapBuffer(staging);
		}
		else
		{
			LOGW("flushPendingOutputTextureHdrDump: staging map failed");
		}

		m_runtime.device().destroyBuffer(staging);
		if (!written)
		{
			LOGW("flushPendingOutputTextureHdrDump: write failed for %s",
			     m_pendingFrameHdrDumpPath.c_str());
		}
		m_pendingFrameHdrDumpPath.clear();
		return written;
	}

	bool SceneTargetAccess::flushPendingOutputTextureDump(std::span<uint8_t> pixels)
	{
		if (pixels.empty() && m_pendingFrameDumpPath.empty())
		{
			return false;
		}

		// The swapchain image is colorAttachment|transferDst only, so it cannot be a copy source.
		// The final-color output texture carries transferSrc and holds exactly the presented pixels.
		const rhi::TextureHandle outputImage = getOutputTextureImage();
		const rhi::Extent2D extent = getDisplayExtent();
		if (outputImage.isNull() || outputImage != outputState.texture || extent.width == 0u || extent.height == 0u)
		{
			LOGW("flushPendingOutputTextureDump: output texture or extent unavailable");
			m_pendingFrameDumpPath.clear();
			return false;
		}

		const uint32_t bytesPerPixel = 4u;
		const uint64_t rowPitch = static_cast<uint64_t>(extent.width) * bytesPerPixel;
		const uint64_t bufferBytes = rowPitch * extent.height;
		if (!pixels.empty() && pixels.size() != bufferBytes)
			return false;
		const bool sourceIsBgra = getOutputTextureFormat() == rhi::TextureFormat::bgra8Unorm;

		rhi::BufferHandle staging = m_runtime.device().createBuffer(rhi::BufferDesc{
			.size = bufferBytes,
			.usage = rhi::BufferUsageFlags::transferDst,
			.memoryUsage = rhi::MemoryUsage::gpuToCpu,
			.debugName = "dumpFrameStaging",
		});
		if (staging.isNull())
		{
			LOGW("flushPendingOutputTextureDump: staging buffer creation failed");
			m_pendingFrameDumpPath.clear();
			return false;
		}

		// Recorded on the upload manager's own graphics submission, which waits for its slot
		// before reusing it. That keeps this copy off the frame ring entirely, so it cannot
		// collide with the frame that is currently in flight.
		const auto copyToken = m_runtime.uploadManager.execute([&](rhi::CommandBuffer& cmd) {
			const std::array<rhi::TextureBarrier, 1> toTransferSrc{
				rhi::TextureBarrier{
					.texture = outputImage,
					.before = outputState.state,
					.after = rhi::ResourceState::TransferSrc,
				},
			};
			const bool transition = outputState.state != rhi::ResourceState::TransferSrc;
			if (transition) cmd.resourceBarrier(toTransferSrc, {});
			rhi::ComputeEncoder* copy = cmd.beginComputePass();
			copy->copyTextureToBuffer(rhi::BufferTextureCopyDesc{
				.buffer = staging,
				.bufferOffset = 0,
				.texture = outputImage,
				.aspect = rhi::TextureAspect::color,
				.width = extent.width,
				.height = extent.height,
				.depth = 1u,
			});
			cmd.endEncoding();
			// Keep the submitted graph's terminal state valid for subsequent consumers.
			if (transition)
			{
				auto restore = toTransferSrc;
				std::swap(restore[0].before, restore[0].after);
				cmd.resourceBarrier(restore, {});
			}
		});

		// The upload graphics submission owns the copy. Do not stall other queues.
		m_runtime.frameScheduler.queue().wait(copyToken);

		const rhi::Result<rhi::MappedBufferRange> mapped =
			m_runtime.device().mapBufferRange(staging, rhi::BufferMapDesc{
				.offset = 0,
				.size = bufferBytes,
				.mode = rhi::BufferMapMode::read,
				.invalidateBeforeRead = true,
			});

		bool written = false;
		if (mapped.succeeded())
		{
			const auto* source = static_cast<const uint8_t*>(mapped.value.data);
			std::vector<uint8_t> scratch;
			if (pixels.empty())
				scratch.resize(static_cast<size_t>(bufferBytes));
			auto rgba = pixels.empty() ? std::span<uint8_t>(scratch) : pixels;
			for (uint64_t index = 0; index < bufferBytes; index += bytesPerPixel)
			{
				// BGRA -> RGBA so the PNG matches what a screenshot tool would show.
				rgba[index + 0u] = sourceIsBgra ? source[index + 2u] : source[index + 0u];
				rgba[index + 1u] = source[index + 1u];
				rgba[index + 2u] = sourceIsBgra ? source[index + 0u] : source[index + 2u];
				rgba[index + 3u] = source[index + 3u];
			}
			m_runtime.device().unmapBuffer(staging);
			written = !pixels.empty() || stbi_write_png(m_pendingFrameDumpPath.c_str(),
			                         static_cast<int>(extent.width),
			                         static_cast<int>(extent.height),
			                         static_cast<int>(bytesPerPixel),
			                         rgba.data(),
			                         static_cast<int>(rowPitch)) != 0;
		}
		else
		{
			LOGW("flushPendingOutputTextureDump: staging map failed");
		}

		m_runtime.device().destroyBuffer(staging);
		if (!pixels.empty())
			return written;
		if (written)
		{
			LOGI("flushPendingOutputTextureDump: wrote %s (%ux%u, %s)",
			     m_pendingFrameDumpPath.c_str(), extent.width, extent.height,
			     sourceIsBgra ? "BGRA->RGBA" : "RGBA");
		}
		else
		{
			LOGW("flushPendingOutputTextureDump: PNG write failed for %s", m_pendingFrameDumpPath.c_str());
		}
		m_pendingFrameDumpPath.clear();
		return written;
	}

}
