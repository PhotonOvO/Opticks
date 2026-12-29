#include "../frame/FrameSubmission.h"
#include <array>
#include "../resources/EnvironmentPath.h"
#include "MaterialResources.h"
#include "SceneResources.h"
#include "SceneAssetResources.h"
#include "../../loader/GltfLoader.h"
#include "../../scene/SceneAsset.h"
#include "../../scene/RgbaMip.h"
#include "SceneUploadPlan.h"
#include "../resources/MipmapGenerator.h"
#include "../../loader/Ktx2Loader.h"
#include "../../scene/SceneAssetView.h"
#include "SceneUploadPlanner.h"
#include "../features/Presentation/ScreenOverlay.h"
#include "../../core/ProfilerMarkers.h"
#include "../resources/BatchUploadContext.h"
#include "../resources/RHIFormatBridge.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <limits>
#include <numeric>
#include <utility>
#include <cstring>
#include <vector>

namespace demo
{
    static constexpr uint32_t virtualTextureBit=0x40000000u;
    // Seven bits per channel in sqrt space. The tagged value remains exactly
    // representable in both DrawUniforms (int) and RT alphaAndWorkflow (float).
    static int32_t gpuWorkflow(int32_t workflow,glm::vec3 specular,bool doubleSided,const MaterialLayers& layers,float transmission)
    {
#if defined(DEMO_FRONTIER_VB2) || defined(DEMO_FRONTIER_METAL_HYBRID)
        const int32_t sides = (doubleSided ? 0x800000 : 0) | (layers.active() ? 0x1000000 : 0);
        if(workflow==1){
            auto encode=[](float v){
                return std::isfinite(v) ? int32_t(std::sqrt(std::clamp(v,0.f,1.f))*127.f+.5f) : 0;
            };
            return sides | (1<<21) | encode(specular.r) | (encode(specular.g)<<7) | (encode(specular.b)<<14);
        }
        // Bit 20 is available on non-paged metallic/roughness materials.
        // Preserve neutral dielectric reflectance at 12-bit precision.
        if(workflow==0 && glm::any(glm::notEqual(specular,glm::vec3(1.f)))){
            const float r=(layers.optical.z-1.f)/(layers.optical.z+1.f);
            const glm::vec3 f=glm::sqrt(glm::clamp(specular*(r*r),0.f,1.f));
            if(f.r==f.g && f.g==f.b)
                return sides | (transmission>0 ? 0x1000000 : 0) | 0x100000 | int(f.r*4095.f+.5f);
            // Chromatic overrides share the existing layered first-hit lookup.
            return sides | 0x1000000 | 0x180000 | int(f.r*63.f+.5f) |
                   (int(f.g*63.f+.5f)<<6) | (int(f.b*63.f+.5f)<<12);
        }
        return sides | workflow;
#else
        return workflow;
#endif
    }
	namespace
	{
		[[nodiscard]] const char* formatDisplayName(rhi::TextureFormat format)
		{
			switch (format)
			{
			case rhi::TextureFormat::bc7UnormBlock: return "BC7_UNORM";
			case rhi::TextureFormat::bc7SrgbBlock: return "BC7_SRGB";
			case rhi::TextureFormat::bgra8Unorm:   return "B8G8R8A8_UNORM";
			case rhi::TextureFormat::rgba8Unorm:   return "R8G8B8A8_UNORM";
			case rhi::TextureFormat::rgba8Srgb:    return "R8G8B8A8_SRGB";
			case rhi::TextureFormat::rgba16Sfloat: return "R16G16B16A16_SFLOAT";
			case rhi::TextureFormat::r11g11b10Ufloat: return "B10G11R11_UFLOAT";
			case rhi::TextureFormat::rg16Sfloat:   return "R16G16_SFLOAT";
			case rhi::TextureFormat::r16Sfloat:    return "R16_SFLOAT";
			case rhi::TextureFormat::d32Sfloat:    return "D32_SFLOAT";
			case rhi::TextureFormat::d24UnormS8:   return "D24_UNORM_S8_UINT";
			case rhi::TextureFormat::d32SfloatS8:  return "D32_SFLOAT_S8_UINT";
			case rhi::TextureFormat::d16Unorm:     return "D16_UNORM";
			case rhi::TextureFormat::astc4x4UnormBlock: return "ASTC_4x4_UNORM";
			case rhi::TextureFormat::astc4x4SrgbBlock:  return "ASTC_4x4_SRGB";
			case rhi::TextureFormat::astc6x6UnormBlock: return "ASTC_6x6_UNORM";
			case rhi::TextureFormat::astc6x6SrgbBlock:  return "ASTC_6x6_SRGB";
			case rhi::TextureFormat::undefined:    return "Undefined";
			default:                               return "Other";
			}
		}

		[[nodiscard]] bool tryAddU64(uint64_t left, uint64_t right, uint64_t& out) noexcept
		{
			if (right > std::numeric_limits<uint64_t>::max() - left)
			{
				return false;
			}
			out = left + right;
			return true;
		}

		[[nodiscard]] bool tryAlignUpU64(uint64_t value, uint64_t alignment, uint64_t& out) noexcept
		{
			const uint64_t safeAlignment = alignment == 0u ? 1u : alignment;
			if ((safeAlignment & (safeAlignment - 1u)) != 0u)
			{
				return false;
			}
			uint64_t rounded = 0;
			if (!tryAddU64(value, safeAlignment - 1u, rounded))
			{
				return false;
			}
			out = rounded & ~(safeAlignment - 1u);
			return true;
		}

		[[nodiscard]] uint32_t textureMipExtent(uint32_t extent, uint32_t mip) noexcept
		{
			return mip >= 32u ? 1u : std::max(extent >> mip, 1u);
		}

        // Build in linear light. A color texture's alpha (coverage or gloss)
        // is linear, as are all channels of data textures. The packed offsets
        // use the very same preflight and upload path as decoded KTX levels.
        void buildRgba8Levels(Ktx2Loader::Ktx2Texture& dst, const rhi::TextureDesc& desc,
                              const uint8_t* source, size_t bytes)
        {
            const bool srgb=desc.format==rhi::TextureFormat::rgba8Srgb;
            uint32_t w=desc.extent.width,h=desc.extent.height;
            dst.width=w;
            dst.height=h;
            dst.format=desc.format;
            dst.mipLevels=MipmapGenerator::calculateMipLevelCount(w,h);
            dst.data.reserve(bytes+bytes/2);
            dst.data.assign(source,source+bytes);
            dst.mipSizes.push_back(bytes);
            dst.mipOffsets.push_back(0);
            while(w>1 || h>1) {
                const uint32_t nw=std::max(w/2,1u), nh=std::max(h/2,1u);
                const size_t offset=dst.data.size(), count=size_t(nw)*nh*4;
                dst.data.resize(offset+count);
                const auto* in=dst.data.data()+dst.mipOffsets.back();
                auto* out=dst.data.data()+offset;
                filterRgbaMip(in,w,h,out,nw,nh,srgb);
                dst.mipOffsets.push_back(offset);
                dst.mipSizes.push_back(count);
                w=nw; h=nh;
            }
        }

		[[nodiscard]] bool validateKtxTextureUpload(
			const Ktx2Loader::Ktx2Texture& texture,
			const rhi::TextureDesc& textureDesc,
			uint64_t sliceOffset,
			uint64_t stagingCapacity,
			std::string& outError)
		{
			const uint32_t mipLevels = textureDesc.mipLevels;
			const uint64_t sliceSize = static_cast<uint64_t>(texture.data.size());
			if (texture.mipOffsets.size() < mipLevels || texture.mipSizes.size() < mipLevels)
			{
				outError = "KTX mip tables do not cover every declared mip";
				return false;
			}
			for (uint32_t mip = 0u; mip < mipLevels; ++mip)
			{
				const uint64_t offset = texture.mipOffsets[mip];
				const uint64_t declaredBytes = texture.mipSizes[mip];
				if (declaredBytes == 0u || offset > sliceSize || declaredBytes > sliceSize - offset)
				{
					outError = "KTX mip range exceeds the decoded payload";
					return false;
				}
				const rhi::BufferTextureCopyDesc region{
					.bufferOffset = offset,
					.aspect = rhi::TextureAspect::color,
					.mipLevel = mip,
					.baseArrayLayer = 0u,
					.layerCount = 1u,
					.width = textureMipExtent(textureDesc.extent.width, mip),
					.height = textureMipExtent(textureDesc.extent.height, mip),
					.depth = 1u,
				};
				const TextureUploadValidationResult validation = validateTextureUploadRegion(
					textureDesc, region, sliceOffset, sliceSize, stagingCapacity);
				if (!validation.valid())
				{
					outError = std::string("KTX mip footprint validation failed: ") +
						textureUploadValidationErrorName(validation.error);
					return false;
				}
				if (validation.requiredBytes > declaredBytes)
				{
					outError = "KTX mip byte range is smaller than its exact format footprint";
					return false;
				}
			}
			return true;
		}

		[[nodiscard]] bool validateRawRgba8TextureUpload(
			const rhi::TextureDesc& textureDesc,
			uint64_t sourceBytes,
			uint64_t sliceOffset,
			uint64_t stagingCapacity,
			std::string& outError)
		{
			const rhi::BufferTextureCopyDesc region{
				.aspect = rhi::TextureAspect::color,
				.mipLevel = 0u,
				.baseArrayLayer = 0u,
				.layerCount = 1u,
				.width = textureDesc.extent.width,
				.height = textureDesc.extent.height,
				.depth = 1u,
			};
			const TextureUploadValidationResult validation = validateTextureUploadRegion(
				textureDesc, region, sliceOffset, sourceBytes, stagingCapacity);
			if (!validation.valid())
			{
				outError = std::string("raw RGBA8 footprint validation failed: ") +
					textureUploadValidationErrorName(validation.error);
				return false;
			}
			if (validation.requiredBytes != sourceBytes)
			{
				outError = "raw RGBA8 payload is not the exact decoded format footprint";
				return false;
			}
			return true;
		}

		[[nodiscard]] bool isUploadableGltfImage(const GltfImageData& imageData)
		{
			return (!imageData.pixels.empty() && imageData.width > 0 && imageData.height > 0)
				|| (imageData.isKtx2 && (!imageData.ktx2Data.empty() || !imageData.uri.empty()));
		}


		[[nodiscard]] bool tryLoadKtx2Texture(const GltfModel& model,
		                                      const GltfImageData& imageData,
		                                      Ktx2Loader& loader,
		                                      Ktx2Loader::Ktx2Texture& outTexture,
		                                      std::filesystem::path* outPath = nullptr)
		{
			if (imageData.isKtx2 && !imageData.ktx2Data.empty())
			{
				if (outPath != nullptr)
				{
					*outPath = imageData.uri.empty()
						           ? std::filesystem::path("<embedded KTX2>")
						           : std::filesystem::path(imageData.uri);
				}
				return loader.loadFromMemory(imageData.ktx2Data.data(), imageData.ktx2Data.size(), outTexture);
			}

			const std::filesystem::path sourceDirectory(model.sourceDirectory);
			const std::filesystem::path imagePath = imageData.isKtx2 && !imageData.uri.empty()
				                                        ? sourceDirectory / std::filesystem::path(imageData.uri)
				                                        : Ktx2Loader::buildSidecarPath(sourceDirectory, imageData.uri);
			if (outPath != nullptr)
			{
				*outPath = imagePath;
			}

			return !imagePath.empty() && std::filesystem::exists(imagePath) && loader.load(imagePath, outTexture);
		}

		[[nodiscard]] const GltfImageData* findRawImageFallback(const GltfModel& model, const GltfImageData& imageData)
		{
			if (!imageData.pixels.empty() && imageData.width > 0 && imageData.height > 0)
			{
				return &imageData;
			}

			if (imageData.fallbackImage >= 0 && static_cast<size_t>(imageData.fallbackImage) < model.images.size())
			{
				const GltfImageData& fallback = model.images[static_cast<size_t>(imageData.fallbackImage)];
				if (!fallback.pixels.empty() && fallback.width > 0 && fallback.height > 0)
				{
					return &fallback;
				}
			}

			return nullptr;
		}

		[[nodiscard]] uint64_t rawImageUploadBytes(const GltfModel& model, const GltfImageData& imageData)
		{
			const GltfImageData* rawImage = findRawImageFallback(model, imageData);
			return rawImage != nullptr ? static_cast<uint64_t>(rawImage->pixels.size()) : 0;
		}

		[[nodiscard]] uint64_t computeSelectedBatchUploadSize(const GltfModel& model,
		                                                      std::span<const uint32_t> textureIndices,
		                                                      std::span<const uint32_t> meshIndices)
		{
			uint64_t totalSize = 0;
			Ktx2Loader ktx2Loader;

			for (const uint32_t textureIndex : textureIndices)
			{
				if (textureIndex >= model.images.size() || !isUploadableGltfImage(model.images[textureIndex]))
				{
					continue;
				}

				const GltfImageData& imageData = model.images[textureIndex];
				Ktx2Loader::Ktx2Texture ktxTexture;
				const bool hasKtx2Sidecar = tryLoadKtx2Texture(model, imageData, ktx2Loader, ktxTexture);

				if (hasKtx2Sidecar)
				{
					totalSize += std::max(static_cast<uint64_t>(ktxTexture.data.size()),
					                      rawImageUploadBytes(model, imageData));
					totalSize += 16; // alignment padding for KTX allocations
				}
				else
				{
					totalSize += rawImageUploadBytes(model, imageData);
					totalSize += 4; // alignment padding for raw pixel allocations
				}
			}

			for (const uint32_t meshIndex : meshIndices)
			{
				if (meshIndex >= model.meshes.size())
				{
					continue;
				}

				const auto& meshData = model.meshes[meshIndex];
				if (meshData.positions.empty() || meshData.indices.empty())
				{
					continue;
				}

				const uint64_t vertexCount = static_cast<uint64_t>(meshData.positions.size() / 3);
				totalSize += vertexCount * 48ull;
				totalSize += static_cast<uint64_t>(meshData.indices.size()) * sizeof(uint32_t);
				totalSize += 8; // alignment padding for vertex (alignof(float)) + index (alignof(uint32_t)) allocations
			}

			return totalSize;
		}

		[[nodiscard]] uint64_t computeSelectedMeshUploadSize(const GltfModel& model,
		                                                     std::span<const uint32_t> meshIndices)
		{
			uint64_t totalSize = 0;

			for (const uint32_t meshIndex : meshIndices)
			{
				if (meshIndex >= model.meshes.size())
				{
					continue;
				}

				const auto& meshData = model.meshes[meshIndex];
				if (meshData.positions.empty() || meshData.indices.empty())
				{
					continue;
				}

				const uint64_t vertexCount = static_cast<uint64_t>(meshData.positions.size() / 3);
				totalSize += vertexCount * 48ull;
				totalSize += static_cast<uint64_t>(meshData.indices.size()) * sizeof(uint32_t);
				totalSize += 8;
			}

			return totalSize;
		}

		struct TextureUploadDiagnostics
		{
			uint32_t mipGenerationCount{0};
			uint32_t maxWidth{0};
			uint32_t maxHeight{0};
		};

		[[nodiscard]] TextureUploadDiagnostics gatherTextureUploadDiagnostics(const GltfModel& model,
		                                                                      std::span<const uint32_t> textureIndices)
		{
			TextureUploadDiagnostics diagnostics{};
			Ktx2Loader ktx2Loader;

			for (const uint32_t textureIndex : textureIndices)
			{
				if (textureIndex >= model.images.size() || !isUploadableGltfImage(model.images[textureIndex]))
				{
					continue;
				}

				const GltfImageData& imageData = model.images[textureIndex];
				diagnostics.maxWidth = std::max(diagnostics.maxWidth, static_cast<uint32_t>(imageData.width));
				diagnostics.maxHeight = std::max(diagnostics.maxHeight, static_cast<uint32_t>(imageData.height));

				Ktx2Loader::Ktx2Texture ktxTexture;
				const bool hasKtx2Sidecar = tryLoadKtx2Texture(model, imageData, ktx2Loader, ktxTexture);

				if (!hasKtx2Sidecar)
				{
					const uint32_t width = static_cast<uint32_t>(imageData.width);
					const uint32_t height = static_cast<uint32_t>(imageData.height);
					if (MipmapGenerator::calculateMipLevelCount(width, height) > 1u)
					{
						++diagnostics.mipGenerationCount;
					}
				}
			}

			return diagnostics;
		}

		[[nodiscard]] shaderio::DrawUniforms buildInstanceShadowDrawUniforms(const MeshRecord& mesh,
		                                                             const SceneUploadResult::SceneDrawRecord&
		                                                             drawRecord)
		{
			shaderio::DrawUniforms drawData = SceneAssetResources::buildShadowDrawUniforms(mesh);
			drawData.modelMatrix = drawRecord.worldTransform;
			drawData.prevModelMatrix = drawRecord.worldTransform;
			drawData.alphaMode = static_cast<int32_t>(drawRecord.alphaMode);
			drawData.alphaCutoff = drawRecord.alphaCutoff;
			return drawData;
		}

		void partitionShadowPackedMeshes(std::vector<ShadowPackedMesh>& meshes)
		{
			std::stable_partition(
				meshes.begin(), meshes.end(),
				[](const ShadowPackedMesh& mesh)
				{
					return mesh.drawData.alphaMode != shaderio::LAlphaMask;
				});
		}

		[[nodiscard]] glm::vec4 computeBoundsSphere(const MeshRecord& mesh, const glm::mat4& transform)
		{
			const std::array<glm::vec3, 8> corners{
				{
					{mesh.localBoundsMin.x, mesh.localBoundsMin.y, mesh.localBoundsMin.z},
					{mesh.localBoundsMax.x, mesh.localBoundsMin.y, mesh.localBoundsMin.z},
					{mesh.localBoundsMin.x, mesh.localBoundsMax.y, mesh.localBoundsMin.z},
					{mesh.localBoundsMax.x, mesh.localBoundsMax.y, mesh.localBoundsMin.z},
					{mesh.localBoundsMin.x, mesh.localBoundsMin.y, mesh.localBoundsMax.z},
					{mesh.localBoundsMax.x, mesh.localBoundsMin.y, mesh.localBoundsMax.z},
					{mesh.localBoundsMin.x, mesh.localBoundsMax.y, mesh.localBoundsMax.z},
					{mesh.localBoundsMax.x, mesh.localBoundsMax.y, mesh.localBoundsMax.z},
				}
			};

			glm::vec3 boundsMin(std::numeric_limits<float>::max());
			glm::vec3 boundsMax(std::numeric_limits<float>::lowest());
			for (const glm::vec3& corner : corners)
			{
				const glm::vec3 worldCorner = glm::vec3(transform * glm::vec4(corner, 1.0f));
				boundsMin = glm::min(boundsMin, worldCorner);
				boundsMax = glm::max(boundsMax, worldCorner);
			}

			const glm::vec3 center = 0.5f * (boundsMin + boundsMax);
			return glm::vec4(center, glm::length(boundsMax - center));
		}
	} // namespace

	static void destroyUploadBufferRecord(rhi::Device* device, UploadBufferRecord& buffer)
	{
		ASSERT(buffer.isNull() || !buffer.buffer.isNull(),
		       "UploadBufferRecord must be RHI-owned (native VMA records no longer exist)");
		if (!buffer.buffer.isNull() && device != nullptr)
		{
			device->destroyBuffer(buffer.buffer);
		}
		buffer = {};
	}

	static void destroyUploadBufferRecord(rhi::Device* device, const UploadBufferRecord& buffer)
	{
		if (buffer.isNull())
		{
			return;
		}
		ASSERT(!buffer.buffer.isNull(),
		       "UploadBufferRecord must be RHI-owned (native VMA records no longer exist)");
		if (device != nullptr)
		{
			device->destroyBuffer(buffer.buffer);
		}
	}


	SceneAssetResources::SceneAssetResources(SceneTransfers& uploads, RasterDeviceState& state, RasterFrameResources& frames)
		: m_uploads(uploads), m_deviceState(state), m_frames(frames), m_materials(std::make_unique<MaterialResources>())
	{
	}

	SceneAssetResources::~SceneAssetResources() = default;

	rhi::SamplerHandle SceneAssetResources::sampler() const { return m_materials->materialSamplerHandle; }
	void SceneAssetResources::destroySampler()
	{
		m_deviceState.m_runtime.device().destroySampler(m_materials->materialSamplerHandle);
		m_materials->materialSamplerHandle = {};
	}
    rhi::TextureHandle SceneAssetResources::physicalTexture(TextureHandle handle) const {
        auto* record=m_materials->texturePool.tryGet(handle);
        return record?record->cold.ownedTexture:rhi::TextureHandle{};
    }
    rhi::BufferHandle SceneAssetResources::textureFeedback() const {return m_materials->feedback;}
    void SceneAssetResources::bindTextureFeedback(rhi::BufferHandle buffer) {
        auto next=buffer.isNull()?m_emptyFeedback:buffer;
        if(next!=m_materials->feedback) {
            m_materials->feedback=next;
            m_materials->markDescriptorsDirty();
        }
    }
    rhi::TextureHandle SceneTransfers::physicalTexture(TextureHandle handle) const {
        return m_sceneAssets->physicalTexture(handle);
    }
    rhi::BufferHandle SceneTransfers::textureFeedback() const {
        return m_sceneAssets?m_sceneAssets->textureFeedback():rhi::BufferHandle{};
    }
    void SceneTransfers::bindTextureFeedback(rhi::BufferHandle buffer) {
        m_sceneAssets->bindTextureFeedback(buffer);
    }
	void SceneAssetResources::resetBindings()
	{
		m_materialBindings.shutdown(m_deviceState.m_runtime.device());
        m_materials->feedback={};
        if(!m_emptyFeedback.isNull())m_deviceState.m_runtime.device().destroyBuffer(m_emptyFeedback);
        m_emptyFeedback={};
		m_materials->resetBindings(0);
	}
	rhi::ArgumentTableHandle SceneAssetResources::defaultTable() const { return m_materials->materialArgumentTable; }
	rhi::ArgumentTableHandle SceneAssetResources::table(uint32_t slot) const { return m_materials->materialArgumentTables[slot]; }
	bool SceneAssetResources::needsUpdate(uint32_t slot) const { return m_materials->needsUpdate(slot); }
	void SceneAssetResources::markUpdated(uint32_t slot) { m_materials->markUpdated(slot); }

	shaderio::DrawUniforms SceneAssetResources::buildShadowDrawUniforms(const MeshRecord& mesh)
	{
		shaderio::DrawUniforms drawData{};
		drawData.modelMatrix = mesh.transform;
		drawData.prevModelMatrix = mesh.transform;
		drawData.baseColorFactor = mesh.baseColorFactor;
		drawData.baseColorTextureIndex = mesh.baseColorTextureIndex;
		drawData.normalTextureIndex = mesh.normalTextureIndex;
		drawData.metallicRoughnessTextureIndex = mesh.metallicRoughnessTextureIndex;
		drawData.occlusionTextureIndex = mesh.occlusionTextureIndex;
		drawData.emissiveTextureIndex = mesh.emissiveTextureIndex;
		drawData.metallicFactor = mesh.metallicFactor;
		drawData.roughnessFactor = mesh.roughnessFactor;
		drawData.normalScale = mesh.normalScale;
		drawData.occlusionStrength = mesh.occlusionStrength;
		drawData.emissiveFactor = mesh.emissiveFactor;
		drawData.materialWorkflow = mesh.materialWorkflow;
		drawData.alphaMode = mesh.alphaMode;
		drawData.alphaCutoff = mesh.alphaCutoff;
		return drawData;
	}

	const auto* SceneAssetResources::tryGetTextureHot(TextureHandle handle) const
	{
		const MaterialResources::TextureRecord* textureRecord = m_materials->texturePool.tryGet(handle);
		return textureRecord != nullptr ? &textureRecord->hot : nullptr;
	}

	const auto* SceneAssetResources::tryGetMaterial(MaterialHandle handle) const
	{
		return std::as_const(*m_materials).materialPool.tryGet(handle);
	}

	auto* SceneAssetResources::tryGetMaterial(MaterialHandle handle)
	{
		return m_materials->materialPool.tryGet(handle);
	}

	const auto* SceneAssetResources::tryGetTextureCold(TextureHandle handle) const
	{
		const MaterialResources::TextureRecord* textureRecord = m_materials->texturePool.tryGet(handle);
		return textureRecord != nullptr ? &textureRecord->cold : nullptr;
	}

	void SceneAssetResources::resetMaterials()
	{
		*m_materials = MaterialResources{};
		if (m_deviceState.m_backend == rhi::BackendType::d3d12)
		{
			// Frame-local tables and overlapping scene-transaction generations share
			// D3D12's 2048-entry shader-visible sampler heap. The table must still cover the
			// range the shader declares, because CreateGraphicsPipelineState rejects a root
			// signature whose descriptor range is shorter than the shader's array
			// (id 690 / E_INVALIDARG). Use the same capacity the shaders compile against.
			m_materials->maxTextures = shaderio::LMaterialTextureCapacity;
		}
		else if (m_deviceState.m_backend == rhi::BackendType::metal)
		{
			// Metal shader functions expose at most 128 read-only texture arguments.
			// A single shared sampler keeps this table below the independent sampler limit.
			m_materials->maxTextures = shaderio::LMetalMaterialTextureCapacity;
		}
	}

	void SceneAssetResources::createDefaults(rhi::CommandBuffer& rhiCmd)
	{
		constexpr std::array<uint8_t, 4> defaultWhitePixel{255, 255, 255, 255};
		constexpr std::array<uint8_t, 4> defaultNormalPixel{128, 128, 255, 255};
		const RasterTypes::UploadedImageHandles whiteFallbackImage = m_uploads.uploadRawRgba8Image(
			rhiCmd, defaultWhitePixel, 1, 1, "DefaultWhiteMaterialTexture");
		const TextureHandle whiteFallbackTexture = m_materials->texturePool.emplace(MaterialResources::TextureRecord{
			.hot =
			{
				.runtimeKind = MaterialResources::TextureRuntimeKind::materialSampled,
				.sampledViewHandle = whiteFallbackImage.view,
			},
			.cold =
			{
				.ownedTexture = whiteFallbackImage.texture,
				.ownedTextureView = whiteFallbackImage.view,
				.sourceExtent = {whiteFallbackImage.width, whiteFallbackImage.height},
			},
		});

		const RasterTypes::UploadedImageHandles normalFallbackImage = m_uploads.uploadRawRgba8Image(
			rhiCmd, defaultNormalPixel, 1, 1, "DefaultNormalMaterialTexture");
		const TextureHandle normalFallbackTexture = m_materials->texturePool.emplace(MaterialResources::TextureRecord{
			.hot =
			{
				.runtimeKind = MaterialResources::TextureRuntimeKind::materialSampled,
				.sampledViewHandle = normalFallbackImage.view,
			},
			.cold =
			{
				.ownedTexture = normalFallbackImage.texture,
				.ownedTextureView = normalFallbackImage.view,
				.sourceExtent = {normalFallbackImage.width, normalFallbackImage.height},
			},
		});

		m_materials->sampleMaterials[0] = m_materials->materialPool.emplace(MaterialResources::MaterialRecord{
			.baseColorTexture = whiteFallbackTexture,
			.descriptorIndex = 0,
			.debugName = "default-white-material",
		});
		m_materials->sampleMaterials[1] = m_materials->materialPool.emplace(MaterialResources::MaterialRecord{
			.baseColorTexture = normalFallbackTexture,
			.descriptorIndex = 1,
			.debugName = "default-normal-material",
		});
		m_deviceState.m_device.viewportTextureHandle = m_materials->texturePool.emplace(MaterialResources::TextureRecord{
			.hot =
			{
				.runtimeKind = MaterialResources::TextureRuntimeKind::outputTexture,
				.viewportAttachmentIndex = 0,
			},
		});
	}

	void SceneAssetResources::destroyMaterials()
	{
		std::vector<TextureHandle> texturesToDestroy;
		m_materials->texturePool.forEachActive(
			[&](TextureHandle handle, const MaterialResources::TextureRecord&)
			{
				texturesToDestroy.push_back(handle);
			});
		for (const TextureHandle handle : texturesToDestroy)
		{
			const MaterialResources::TextureColdData* textureCold = tryGetTextureCold(handle);
			if (textureCold != nullptr)
			{
				if (!textureCold->ownedTextureView.isNull())
				{
					m_deviceState.m_runtime.device().destroyTextureView(textureCold->ownedTextureView);
				}
				if (!textureCold->ownedTexture.isNull())
				{
					m_deviceState.m_runtime.device().destroyTexture(textureCold->ownedTexture);
				}
			}
			m_materials->texturePool.destroy(handle);
		}

		std::vector<MaterialHandle> materialsToDestroy;
		m_materials->materialPool.forEachActive(
			[&](MaterialHandle handle, const MaterialResources::MaterialRecord&)
			{
				materialsToDestroy.push_back(handle);
			});
		for (const MaterialHandle handle : materialsToDestroy)
		{
			m_materials->materialPool.destroy(handle);
		}
	}

	void SceneAssetResources::initMeshBinding()
	{
		if (m_uploads.m_resourceBinding.mesh != nullptr)
		{
			m_uploads.m_resourceBinding.mesh->init(m_deviceState.m_runtime.devicePtr(), m_deviceState.m_device.staticBufferUploadPolicy);
		}
	}

	void SceneAssetResources::destroyMeshBinding()
	{
		if (m_uploads.m_resourceBinding.mesh != nullptr)
		{
			m_uploads.m_resourceBinding.mesh->deinit();
		}
	}

	void SceneAssetResources::createMaterialArgumentTable()
	{
#ifdef DEMO_FRONTIER_VB2
        if(m_deviceState.m_backend!=rhi::BackendType::vulkan && m_emptyFeedback.isNull()) {
            m_emptyFeedback=m_deviceState.m_runtime.device().createBuffer({
                .size=16,.usage=rhi::BufferUsageFlags::storage,.allowArgumentTableBinding=true,
                .debugName="Frontier.DefaultVTFeedback"});
            m_materials->feedback=m_emptyFeedback;
        }
#endif
		// Create per-frame material bind groups early - needed for pipeline layout creation
		const auto layoutEntries = m_materials->buildLayout(m_deviceState.m_backend == rhi::BackendType::metal);
		const uint32_t frameCount = std::max<uint32_t>(1u, m_frames.m_perFrame.frameUserData.size());
		m_materials->resetBindings(frameCount);

		const rhi::ArgumentLayoutHandle materialLayout = m_materialBindings.layout(m_deviceState.m_runtime.device(),
			layoutEntries, "material-texture-bind-group");
		for (uint32_t frameIndex = 0; frameIndex < frameCount; ++frameIndex)
		{
			m_materials->materialArgumentTables.push_back(m_materialBindings.persistent(m_deviceState.m_runtime.device(), materialLayout, "material-texture-bind-group"));
		}

		m_materials->materialArgumentTable =
			m_materials->materialArgumentTables.empty()
				? rhi::ArgumentTableHandle{}
				: m_materials->materialArgumentTables.front();
	}

	void SceneAssetResources::ensureMaterialTables()
	{
		if (m_materials->materialArgumentTables.size() < m_frames.m_perFrame.frameUserData.size())
		{
			const auto layoutEntries = m_materials->buildLayout(m_deviceState.m_backend == rhi::BackendType::metal);
			const size_t existingCount = m_materials->materialArgumentTables.size();
			m_materials->reserveTables(m_frames.m_perFrame.frameUserData.size());
			const rhi::ArgumentLayoutHandle materialLayout = m_materialBindings.layout(m_deviceState.m_runtime.device(),
				layoutEntries, "material-texture-bind-group");
			for (size_t frameIndex = existingCount; frameIndex < m_frames.m_perFrame.frameUserData.size(); ++frameIndex)
			{
				m_materials->materialArgumentTables.push_back(m_materialBindings.persistent(m_deviceState.m_runtime.device(), materialLayout, "material-texture-bind-group"));
			}
		}
	}

	void SceneAssetResources::initializeBindings()
	{
		// Wave 8: shared material sampler for combinedImageSampler ArgumentWrites, created once
		// through the RHI (linear mag/min/mip, repeat, full LOD range).
		if (m_materials->materialSamplerHandle.isNull())
		{
			m_materials->materialSamplerHandle = m_deviceState.m_runtime.device().createSampler(rhi::SamplerDesc{
				.magFilter = rhi::Filter::linear,
				.minFilter = rhi::Filter::linear,
				.mipmapMode = rhi::MipmapMode::linear,
				.addressModeU = rhi::AddressMode::repeat,
				.addressModeV = rhi::AddressMode::repeat,
				.addressModeW = rhi::AddressMode::repeat,
				.anisotropyEnable = true,
				.maxAnisotropy = 8.0f,
				// maxLod stays at the SamplerDesc default (1000.0f = full LOD range).
				.debugName = "MaterialSampler",
			});
		}

		// Demo material slots: Metal binds the textures and one shared sampler
		// separately; Vulkan and D3D12 retain their combined descriptor contract.
		const bool useSeparateSamplerBinding = m_deviceState.m_backend == rhi::BackendType::metal;
		for (uint32_t slot = 0; slot < RasterTypes::kDemoMaterialSlotCount; ++slot)
		{
			const MaterialHandle materialHandle = m_materials->sampleMaterials[slot];
			const MaterialResources::MaterialRecord* material = tryGetMaterial(materialHandle);
			ASSERT(material != nullptr, "Sample material handle must resolve to an active pool entry");
			ASSERT(material->descriptorIndex < RasterTypes::kDemoMaterialSlotCount,
			       "Sample material descriptor index must stay in [0, kDemoMaterialSlotCount)");

			const MaterialResources::TextureHotData* textureHot = tryGetTextureHot(material->baseColorTexture);
			ASSERT(textureHot != nullptr, "Material texture handle must resolve to an active pool entry");
			ASSERT(textureHot->runtimeKind == MaterialResources::TextureRuntimeKind::materialSampled,
			       "Material descriptor writes require material-sampled textures");

			m_materials->setTexture(material->descriptorIndex, textureHot->sampledViewHandle);
		}
		const auto materialWrites = m_materials->buildWrites({}, useSeparateSamplerBinding);
		for (uint32_t frameIndex = 0; frameIndex < m_materials->materialArgumentTables.size(); ++frameIndex)
		{
			m_deviceState.updateArgumentTable(m_materials->materialArgumentTables[frameIndex], materialWrites.data(),
			                    static_cast<uint32_t>(materialWrites.size()));
			m_materials->markUpdated(frameIndex);
		}
	}

	rhi::ArgumentTableHandle SceneAssetResources::getCurrentMaterialArgumentTable() const
	{
		if (m_materials->materialArgumentTables.empty())
		{
			return m_materials->materialArgumentTable;
		}

		uint32_t frameIndex = 0;
		if (m_deviceState.m_runtime.frameScheduler.frameCount() != 0)
		{
			frameIndex = m_deviceState.m_runtime.frameScheduler.currentFrameIndex();
		}
		if (frameIndex >= m_materials->materialArgumentTables.size())
		{
			return m_materials->materialArgumentTables.front();
		}
		return m_materials->materialArgumentTables[frameIndex];
	}



	SceneUploadResult SceneAssetResources::commitSceneUploadPlan(const SceneAsset& asset, const SceneUploadPlan& plan,
	                                                      rhi::CommandBuffer& cmd)
	{
		VKDEMO_CPU_SCOPE("Renderer.Device.CommitSceneUploadPlan");
		const SceneUploadPlanValidationResult validation =
			SceneUploadPlanner::validate(makeSceneAssetView(asset), plan);
		ASSERT(validation.valid, "SceneUploadPlan validation failed before GPU commit");

		SceneUploadResult result{};
		result.meshes.resize(asset.meshes.size(), kNullMeshHandle);
		result.materials.resize(asset.materials.size(), kNullMaterialHandle);
		result.textures.resize(asset.textures.size(), kNullTextureHandle);

		struct PreparedSceneTextureUpload
		{
			const TextureUploadPlan* plan{nullptr};
			rhi::TextureDesc textureDesc{};
			Ktx2Loader::Ktx2Texture ktx{};
			const uint8_t* source{nullptr};
			size_t sourceSize{0u};
			uint64_t alignment{1u};
			uint64_t sliceOffset{0u};
			bool isKtx{false};
		};
		std::vector<PreparedSceneTextureUpload> preparedTextureUploads;
		preparedTextureUploads.reserve(plan.textures.size());
		uint64_t estimatedTextureUploadBytes = 0;
		uint64_t estimatedVertexUploadBytes = 0;
		uint64_t estimatedIndexUploadBytes = 0;
		for (const TextureUploadPlan& texturePlan : plan.textures)
		{
			if (texturePlan.textureIndex >= asset.textures.size())
			{
				LOGE("Rejecting SceneAsset texture upload before RHI effects: texture index is out of range");
				return result;
			}
			const SceneTexture& texture = asset.textures[texturePlan.textureIndex];
			if (texturePlan.payloadByteSize == 0u ||
				texturePlan.payloadSrcOffset > asset.texturePayload.size() ||
				texturePlan.payloadByteSize > asset.texturePayload.size() - texturePlan.payloadSrcOffset ||
				texturePlan.payloadSrcOffset != texture.payloadOffset ||
				texturePlan.payloadByteSize != texture.payloadSize)
			{
				LOGE("Rejecting SceneAsset texture upload before RHI effects: texture %u payload range is invalid",
				     texturePlan.textureIndex);
				return result;
			}

			PreparedSceneTextureUpload prepared{};
			prepared.plan = &texturePlan;
			prepared.source = asset.texturePayload.data() + texturePlan.payloadSrcOffset;
			prepared.sourceSize = static_cast<size_t>(texturePlan.payloadByteSize);
			prepared.isKtx = texturePlan.payloadKind == TexturePayloadKind::Ktx2Container;
			prepared.alignment = prepared.isKtx ? 16u : 4u;
			if (prepared.isKtx != texture.isKtx2)
			{
				LOGE("Rejecting SceneAsset texture upload before RHI effects: texture %u payload kind is inconsistent",
				     texturePlan.textureIndex);
				return result;
			}

			if (prepared.isKtx)
			{
				const Ktx2ContainerValidationResult containerValidation =
					validateKtx2ContainerRanges(std::span<const uint8_t>{
						prepared.source, prepared.sourceSize});
				if (!containerValidation.valid())
				{
					LOGE("Rejecting SceneAsset KTX texture %u before RHI effects: container-%s",
					     texturePlan.textureIndex,
					     ktx2ContainerValidationErrorName(containerValidation.error));
					return result;
				}
				Ktx2Loader loader;
				if (!loader.loadFromMemory(prepared.source, prepared.sourceSize, prepared.ktx))
				{
					LOGE("Rejecting SceneAsset KTX texture %u before RHI effects: %s",
					     texturePlan.textureIndex, loader.getLastError().c_str());
					return result;
				}
				prepared.source = prepared.ktx.data.data();
				prepared.sourceSize = prepared.ktx.data.size();
				prepared.textureDesc = {
					.dimension = rhi::TextureDimension::e2D,
					.format = prepared.ktx.format,
					.usage = rhi::TextureUsageFlags::sampled | rhi::TextureUsageFlags::transferDst,
					.extent = {prepared.ktx.width, prepared.ktx.height, 1u},
					.mipLevels = std::max(prepared.ktx.mipLevels, 1u),
					.arrayLayers = 1u,
					.debugName = "SceneAssetTexture",
				};
				if (!m_deviceState.m_runtime.device().isFormatSupported(
						prepared.ktx.format, rhi::FormatFeatureFlag::sampledImage))
				{
					LOGE("Rejecting SceneAsset KTX texture %u before RHI effects: unsupported format %s",
					     texturePlan.textureIndex, formatDisplayName(prepared.ktx.format));
					return result;
				}
			}
			else
			{
				if ((texturePlan.format != rhi::TextureFormat::rgba8Unorm &&
					 texturePlan.format != rhi::TextureFormat::rgba8Srgb) ||
					texturePlan.format != uploadFormat(texture.format) ||
					texturePlan.width != texture.width || texturePlan.height != texture.height ||
					texturePlan.mipLevels != 1u || texture.mipLevels != 1u)
				{
					LOGE("Rejecting SceneAsset raw texture %u before RHI effects: raw payload is not one RGBA8 mip",
					     texturePlan.textureIndex);
					return result;
				}
				prepared.textureDesc = {
					.dimension = rhi::TextureDimension::e2D,
					.format = texturePlan.format,
					.usage = rhi::TextureUsageFlags::sampled | rhi::TextureUsageFlags::transferDst,
					.extent = {texturePlan.width, texturePlan.height, 1u},
					.mipLevels = 1u,
					.arrayLayers = 1u,
					.debugName = "SceneAssetTexture",
				};
			}

            // Page tables use alpha as an integer address and have their own
            // coarse level. Never spatially filter them during upload.
            if(plan.generateMaterialMips && !prepared.isKtx &&
               plan.role(texturePlan.textureIndex)==SceneUploadPlan::Role::ordinary &&
               (texturePlan.width>1 || texturePlan.height>1) &&
               !std::any_of(asset.materials.begin(),asset.materials.end(),[&](const auto& m) {
                   return (m.materialWorkflow&0x400000) && m.baseColorTexture>=0 &&
                          uint32_t(m.baseColorTexture)==texturePlan.textureIndex;
               })) {
                std::string error;
                if(!validateRawRgba8TextureUpload(prepared.textureDesc,prepared.sourceSize,0,
                                                  prepared.sourceSize,error)) {
                    LOGE("Cannot generate material mip levels: %s",error.c_str());
                    return result;
                }
                buildRgba8Levels(prepared.ktx,prepared.textureDesc,prepared.source,prepared.sourceSize);
                prepared.source=prepared.ktx.data.data();
                prepared.sourceSize=prepared.ktx.data.size();
                prepared.textureDesc.mipLevels=prepared.ktx.mipLevels;
                prepared.isKtx=true; // Already decoded and stored as explicit subresources.
            }
			uint64_t sliceEnd = 0;
			if (!tryAlignUpU64(estimatedTextureUploadBytes, prepared.alignment, prepared.sliceOffset) ||
				!tryAddU64(prepared.sliceOffset, prepared.sourceSize, sliceEnd))
			{
				LOGE("Rejecting SceneAsset texture upload before RHI effects: aggregate staging layout overflow");
				return result;
			}
			std::string footprintError;
			const bool footprintValid = prepared.isKtx
				? validateKtxTextureUpload(
					prepared.ktx, prepared.textureDesc, prepared.sliceOffset, sliceEnd, footprintError)
				: validateRawRgba8TextureUpload(
					prepared.textureDesc, prepared.sourceSize, prepared.sliceOffset, sliceEnd, footprintError);
			if (!footprintValid)
			{
				LOGE("Rejecting SceneAsset texture %u before RHI effects: %s",
				     texturePlan.textureIndex, footprintError.c_str());
				return result;
			}
			estimatedTextureUploadBytes = sliceEnd;
			preparedTextureUploads.push_back(std::move(prepared));
		}
		for (const MeshUploadPlan& meshPlan : plan.meshes)
		{
			estimatedVertexUploadBytes += meshPlan.vertexByteSize;
			estimatedIndexUploadBytes += meshPlan.indexByteSize;
			// An asset built with buildMeshLod carries a derived LOD index chain per mesh.
			// The mesh storage stages those levels right after the source indices in the same batch
			// context, so leaving them out under-sizes the staging buffer and aborts the upload.
			if (meshPlan.meshIndex < asset.meshLodPayloads.size())
			{
				estimatedIndexUploadBytes +=
					static_cast<uint64_t>(asset.meshLodPayloads[meshPlan.meshIndex].indexData.size())
					* sizeof(uint32_t);
			}
		}

		struct PendingTextureUploadState
		{
			rhi::TextureHandle texture{};
			uint32_t mipLevels{1};
		};

		BatchUploadContext textureBatchUpload;
		textureBatchUpload.init(m_deviceState.m_runtime.device(), static_cast<uint64_t>(estimatedTextureUploadBytes));
		std::vector<PendingTextureUploadState> textureUploadStates;
		BatchUploadContext meshBatchUpload;
		meshBatchUpload.init(m_deviceState.m_runtime.device(),
		                     static_cast<uint64_t>(estimatedVertexUploadBytes + estimatedIndexUploadBytes));
		ASSERT(m_uploads.m_resourceBinding.mesh != nullptr,
		       "SceneTransfers::commitSceneUploadPlan requires an installed mesh resource binding");
		m_uploads.m_resourceBinding.mesh->reserve(estimatedVertexUploadBytes, estimatedIndexUploadBytes, cmd);

		for (PreparedSceneTextureUpload& prepared : preparedTextureUploads)
		{
			const TextureUploadPlan& texturePlan = *prepared.plan;
			if (!result.textures[texturePlan.textureIndex].isNull())
			{
				continue;
			}
			const rhi::TextureFormat rhiFormat = prepared.textureDesc.format;
			const uint32_t width = prepared.textureDesc.extent.width;
			const uint32_t height = prepared.textureDesc.extent.height;
			const uint32_t mipLevels = prepared.textureDesc.mipLevels;
			auto& device = m_deviceState.m_runtime.device();
			const auto index = texturePlan.textureIndex;
			auto allocation = prepared.textureDesc;
			rhi::TextureHandle imageHandle{};
			if (index < plan.placements.size() && plan.placements[index].tiles)
			{
				const auto spec = plan.placements[index];
				if (plan.role(index) != SceneUploadPlan::Role::atlas || prepared.isKtx ||
				    width > spec.width || height > spec.height || width%64 || height%64 ||
				    (width/64)*(height/64) > spec.tiles)
					throw std::invalid_argument("Invalid sparse atlas upload");
				allocation.extent = {spec.width, spec.height, 1};
				std::vector<rhi::SparseTextureMapping> initial;
				for (uint32_t y = 0; y < height/64; ++y)
					for (uint32_t x = 0; x < width/64; ++x)
						initial.push_back({y*(spec.width/64)+x, uint32_t(initial.size())});
				imageHandle = device.createSparseTexture(allocation, spec.tiles);
				if (imageHandle.isNull() || !device.updateSparseTexture(imageHandle, initial))
				{
					if (!imageHandle.isNull()) device.destroyTexture(imageHandle);
					throw std::runtime_error("Cannot map initial texture tiles");
				}
			}
			else
				imageHandle = device.createTexture(allocation);
			const rhi::TextureSubresourceRange imageRange{
				.aspect = rhi::TextureAspect::color,
				.baseMipLevel = 0,
				.levelCount = mipLevels,
				.baseArrayLayer = 0,
				.layerCount = 1,
			};
			const rhi::TextureBarrier uploadBeginBarrier{
				.texture = imageHandle,
				.before = rhi::ResourceState::Undefined,
				.after = rhi::ResourceState::TransferDst,
				.range = imageRange,
			};
			cmd.resourceBarrier(std::span{&uploadBeginBarrier, 1}, {});
			textureUploadStates.push_back(PendingTextureUploadState{.texture = imageHandle, .mipLevels = mipLevels});

			const BatchUploadContext::Slice slice = textureBatchUpload.allocate(
				prepared.sourceSize, prepared.alignment);
			ASSERT(slice.offset == prepared.sliceOffset,
			       "SceneAsset texture staging layout changed after preflight");
			std::memcpy(slice.cpuPtr, prepared.source, prepared.sourceSize);
			if (prepared.isKtx)
			{
				for (uint32_t mip = 0; mip < mipLevels; ++mip)
				{
					const rhi::BufferTextureCopyDesc region{
						.bufferOffset = prepared.ktx.mipOffsets[mip],
						.texture = imageHandle,
						.aspect = rhi::TextureAspect::color,
						.mipLevel = mip,
						.baseArrayLayer = 0,
						.layerCount = 1,
						.width = textureMipExtent(width, mip),
						.height = textureMipExtent(height, mip),
						.depth = 1,
					};
					const TextureUploadValidationResult recorded = textureBatchUpload.recordTextureUpload(
						slice, imageHandle, prepared.textureDesc, region);
					ASSERT(recorded.valid(), "Preflighted SceneAsset KTX mip changed before command recording");
				}
			}
			else
			{
				const TextureUploadValidationResult recorded = textureBatchUpload.recordTextureUpload(
					slice,
					imageHandle,
					allocation,
					rhi::BufferTextureCopyDesc{
						.texture = imageHandle,
						.aspect = rhi::TextureAspect::color,
						.mipLevel = 0,
						.baseArrayLayer = 0,
						.layerCount = 1,
						.width = width,
						.height = height,
						.depth = 1,
					});
				ASSERT(recorded.valid(), "Preflighted SceneAsset RGBA8 upload changed before command recording");
			}

			const rhi::TextureViewHandle imageViewHandle = m_deviceState.m_runtime.device().createTextureView(rhi::TextureViewCreateDesc{
				.image = imageHandle,
				.format = rhiFormat,
				.viewType = rhi::ImageViewType::e2D,
				.aspect = rhi::TextureAspect::color,
				.levelCount = mipLevels,
				.layerCount = 1,
			});

            if (std::getenv("MGIP_TRACE_TEXTURES"))
                LOGI("[SceneTexture] index=%u format=%s size=%ux%u mips=%u",
                     texturePlan.textureIndex, formatDisplayName(rhiFormat), width, height, mipLevels);
			result.textures[texturePlan.textureIndex] = m_materials->texturePool.emplace(
				MaterialResources::TextureRecord{
					.hot = {
						.runtimeKind = MaterialResources::TextureRuntimeKind::materialSampled,
						.sampledViewHandle = imageViewHandle,
					},
					.cold = {
						.ownedTexture = imageHandle,
						.ownedTextureView = imageViewHandle,
						.sourceExtent = {width, height},
						.mipLevels = mipLevels,
                        .pageTable = plan.role(texturePlan.textureIndex)==SceneUploadPlan::Role::table,
					},
				});
		}

		for (const MaterialCreatePlan& materialPlan : plan.materials)
		{
			if (materialPlan.materialIndex >= asset.materials.size() || !result.materials[materialPlan.materialIndex].
				isNull())
			{
				continue;
			}

			MaterialResources::MaterialRecord record;
			if (materialPlan.baseColorTexture >= 0 && static_cast<size_t>(materialPlan.baseColorTexture) < result.
				textures.size())
			{
				record.baseColorTexture = result.textures[materialPlan.baseColorTexture];

			}
			if (materialPlan.metallicRoughnessTexture >= 0 && static_cast<size_t>(materialPlan.metallicRoughnessTexture)
				< result.textures.size())
			{
				record.metallicRoughnessTexture = result.textures[materialPlan.metallicRoughnessTexture];
			}
			if (materialPlan.normalTexture >= 0 && static_cast<size_t>(materialPlan.normalTexture) < result.textures.
				size())
			{
				record.normalTexture = result.textures[materialPlan.normalTexture];
			}
			if (materialPlan.occlusionTexture >= 0 && static_cast<size_t>(materialPlan.occlusionTexture) < result.
				textures.size())
			{
				record.occlusionTexture = result.textures[materialPlan.occlusionTexture];
			}
			if (materialPlan.emissiveTexture >= 0 && static_cast<size_t>(materialPlan.emissiveTexture) < result.textures
				.size())
			{
				record.emissiveTexture = result.textures[materialPlan.emissiveTexture];
			}

			record.baseColorFactor = materialPlan.baseColorFactor;
			record.metallicFactor = materialPlan.metallicFactor;
			record.roughnessFactor = materialPlan.roughnessFactor;
			record.normalScale = materialPlan.normalScale;
			record.occlusionStrength = materialPlan.occlusionStrength;
			record.transmissionFactor = materialPlan.transmissionFactor;
			record.layers = materialPlan.layers;
			record.emissiveFactor = materialPlan.emissiveFactor;
			record.alphaMode = materialPlan.alphaMode;
			record.alphaCutoff = materialPlan.alphaCutoff;
			record.doubleSided = materialPlan.doubleSided;
			record.descriptorIndex = static_cast<rhi::ResourceIndex>(materialPlan.materialIndex);
			record.debugName = asset.materials[materialPlan.materialIndex].name.empty()
				                   ? "scene-material"
				                   : asset.materials[materialPlan.materialIndex].name.c_str();

			result.materials[materialPlan.materialIndex] = m_materials->materialPool.emplace(std::move(record));
		}

		for (const MeshUploadPlan& meshPlan : plan.meshes)
		{
			if (meshPlan.meshIndex >= asset.meshes.size() || !result.meshes[meshPlan.meshIndex].isNull())
			{
				continue;
			}

			const SceneMesh& mesh = asset.meshes[meshPlan.meshIndex];
			if (meshPlan.vertexSrcOffset + meshPlan.vertexByteSize > asset.vertexPayload.size()
				|| meshPlan.indexSrcOffset + meshPlan.indexByteSize > asset.indexPayload.size())
			{
				continue;
			}

			const uint8_t* vertexBegin = asset.vertexPayload.data() + meshPlan.vertexSrcOffset;
			const uint32_t* indexBegin = reinterpret_cast<const uint32_t*>(asset.indexPayload.data() + meshPlan.
				indexSrcOffset);
			// Derived LOD indices for this mesh, when the asset carries a chain.
			std::span<const uint32_t> derivedIndices{};
			if (meshPlan.meshIndex < asset.meshLodPayloads.size())
			{
				const SceneAsset::MeshLodPayload& lodPayload = asset.meshLodPayloads[meshPlan.meshIndex];
				if (!lodPayload.indexData.empty())
				{
					derivedIndices = std::span<const uint32_t>(lodPayload.indexData.data(),
					                                           lodPayload.indexData.size());
				}
			}

			SceneMeshData sceneMeshData{
				.interleavedVertexData = std::span<const uint8_t>(vertexBegin,
				                                                  static_cast<size_t>(meshPlan.vertexByteSize)),
				.vertexCount = meshPlan.vertexCount,
				.indices = std::span<const uint32_t>(indexBegin, meshPlan.indexCount),
				.derivedIndices = derivedIndices,
				.transform = mesh.exportTransform,
				.materialIndex = static_cast<int32_t>(mesh.materialIndex),
				.pageRanges = meshPlan.pageRanges,
			};

			MeshHandle meshHandle = m_uploads.m_resourceBinding.mesh->uploadMesh(sceneMeshData, cmd, &meshBatchUpload);
			if (meshHandle.isNull())
			{
				continue;
			}

			result.meshes[meshPlan.meshIndex] = meshHandle;

			const SceneMaterial* material = mesh.materialIndex < asset.materials.size()
				                                ? &asset.materials[mesh.materialIndex]
				                                : nullptr;
			if (material != nullptr)
			{
				m_uploads.m_resourceBinding.mesh->setMeshAlphaMode(meshHandle, material->alphaMode, material->alphaCutoff);
				auto slot=[&](int32_t index) -> int32_t {
                    if(index<0)return -1;
                    uint32_t tag=plan.role(index)==SceneUploadPlan::Role::table?virtualTextureBit:0u;
                    return int32_t(tag|(SceneTransfers::getGltfTextureBaseIndex()+index));
                };
                m_uploads.m_resourceBinding.mesh->setMeshMaterialData(meshHandle,
				                               material->baseColorFactor,
				                               slot(material->baseColorTexture),
                                                       slot(material->normalTexture),
                                                       slot(material->metallicRoughnessTexture),
                                                       slot(material->occlusionTexture),
                                                       slot(material->emissiveTexture),
                                                        material->metallicFactor,
				                               material->roughnessFactor,
				                               material->normalScale,
				                               material->occlusionStrength,
				                               glm::vec4(material->emissiveFactor, material->transmissionFactor),
				                               gpuWorkflow(material->materialWorkflow, material->specularFactor, material->doubleSided, material->layers, material->transmissionFactor));

				if (material->alphaMode == shaderio::LAlphaOpaque)
				{
					result.opaqueMeshIndices.push_back(meshPlan.meshIndex);
					result.shadowCasterIndices.push_back(meshPlan.meshIndex);
				}
				else if (material->alphaMode == shaderio::LAlphaMask)
				{
					result.alphaTestMeshIndices.push_back(meshPlan.meshIndex);
					result.shadowCasterIndices.push_back(meshPlan.meshIndex);
				}
				else
				{
					result.transparentMeshIndices.push_back(meshPlan.meshIndex);
				}
			}
			else
			{
				result.opaqueMeshIndices.push_back(meshPlan.meshIndex);
				result.shadowCasterIndices.push_back(meshPlan.meshIndex);
			}
		}

		result.instanceToDrawRecord.assign(plan.instances.instances.size(), UINT32_MAX);
		result.drawCommandToDrawRecord.assign(plan.drawCommands.size(), UINT32_MAX);
		result.drawRecords.reserve(plan.drawCommands.empty()
			                           ? plan.instances.instances.size()
			                           : plan.drawCommands.size());

		auto appendDrawRecord = [&](uint32_t instanceIndex,
		                            uint32_t meshIndex,
		                            uint32_t materialIndex,
		                            const glm::mat4& worldTransform,
		                            SceneDrawBucket bucket,
		                            const glm::vec4& boundsSphere) -> uint32_t
		{
			if (meshIndex >= result.meshes.size())
			{
				return UINT32_MAX;
			}

			const MeshHandle meshHandle = result.meshes[meshIndex];
			if (meshHandle.isNull())
			{
				return UINT32_MAX;
			}

			MaterialHandle materialHandle = kNullMaterialHandle;
			if (materialIndex < result.materials.size())
			{
				materialHandle = result.materials[materialIndex];
			}

			const uint32_t alphaMode = bucket == SceneDrawBucket::Transparent
				                           ? shaderio::LAlphaBlend
				                           : (bucket == SceneDrawBucket::AlphaMask
					                              ? shaderio::LAlphaMask
					                              : shaderio::LAlphaOpaque);
			float alphaCutoff = 0.5f;
			if (materialIndex < asset.materials.size())
			{
				alphaCutoff = asset.materials[materialIndex].alphaCutoff;
			}

			const uint32_t drawRecordIndex = static_cast<uint32_t>(result.drawRecords.size());
			result.drawRecords.push_back(SceneUploadResult::SceneDrawRecord{
				.instanceIndex = instanceIndex,
				.meshIndex = meshIndex,
				.materialIndex = materialIndex,
				.meshHandle = meshHandle,
				.materialHandle = materialHandle,
				.worldTransform = worldTransform,
				.boundsSphere = boundsSphere,
				.alphaMode = alphaMode,
				.alphaCutoff = alphaCutoff,
			});
			result.drawMeshHandles.push_back(meshHandle);
			if (bucket == SceneDrawBucket::Transparent)
			{
				result.transparentDrawIndices.push_back(drawRecordIndex);
				result.transparentDrawDistances.push_back(0.0f);
			}
			else if (bucket == SceneDrawBucket::AlphaMask)
			{
				result.shadowCasterDrawIndices.push_back(drawRecordIndex);
				result.alphaTestDrawIndices.push_back(drawRecordIndex);
			}
			else
			{
				result.shadowCasterDrawIndices.push_back(drawRecordIndex);
				result.opaqueDrawIndices.push_back(drawRecordIndex);
			}
			return drawRecordIndex;
		};

		if (!plan.drawCommands.empty())
		{
			for (uint32_t commandIndex = 0; commandIndex < static_cast<uint32_t>(plan.drawCommands.size()); ++
			     commandIndex)
			{
				const DrawCommandBuildPlan& command = plan.drawCommands[commandIndex];
				if (command.instanceIndex >= plan.instances.instances.size())
				{
					continue;
				}

				const SceneDrawInstance& instance = plan.instances.instances[command.instanceIndex];
				glm::vec4 boundsSphere(0.0f);
				for (const InstanceCullRecord& cullRecord : plan.cullRecords)
				{
					if (cullRecord.instanceIndex == command.instanceIndex)
					{
						boundsSphere = cullRecord.boundingSphere;
						break;
					}
				}

				const uint32_t drawRecordIndex = appendDrawRecord(command.instanceIndex,
				                                                  command.meshIndex,
				                                                  command.materialIndex,
				                                                  instance.worldTransform,
				                                                  command.bucket,
				                                                  boundsSphere);
				if (drawRecordIndex == UINT32_MAX)
				{
					continue;
				}
				result.drawCommandToDrawRecord[commandIndex] = drawRecordIndex;
				if (command.instanceIndex < result.instanceToDrawRecord.size()
					&& result.instanceToDrawRecord[command.instanceIndex] == UINT32_MAX)
				{
					result.instanceToDrawRecord[command.instanceIndex] = drawRecordIndex;
				}
			}
		}
		else
		{
			for (uint32_t instanceIndex = 0; instanceIndex < static_cast<uint32_t>(plan.instances.instances.size()); ++
			     instanceIndex)
			{
				const SceneDrawInstance& instance = plan.instances.instances[instanceIndex];
				SceneDrawBucket bucket = SceneDrawBucket::Opaque;
				if (instance.materialIndex < asset.materials.size())
				{
					const int32_t alphaMode = asset.materials[instance.materialIndex].alphaMode;
					bucket = alphaMode == shaderio::LAlphaBlend
						         ? SceneDrawBucket::Transparent
						         : (alphaMode == shaderio::LAlphaMask
							            ? SceneDrawBucket::AlphaMask
							            : SceneDrawBucket::Opaque);
				}

				glm::vec4 boundsSphere(0.0f);
				for (const InstanceCullRecord& cullRecord : plan.cullRecords)
				{
					if (cullRecord.instanceIndex == instanceIndex)
					{
						boundsSphere = cullRecord.boundingSphere;
						break;
					}
				}

				const uint32_t drawRecordIndex = appendDrawRecord(instanceIndex,
				                                                  instance.meshIndex,
				                                                  instance.materialIndex,
				                                                  instance.worldTransform,
				                                                  bucket,
				                                                  boundsSphere);
				if (drawRecordIndex != UINT32_MAX)
				{
					result.instanceToDrawRecord[instanceIndex] = drawRecordIndex;
				}
			}
		}

		textureBatchUpload.executeUploads(cmd);
		result.meshCopyCount = meshBatchUpload.operationCount();
		result.meshUploadBytes = meshBatchUpload.usedBytes();
		meshBatchUpload.executeUploads(cmd);

		for (const PendingTextureUploadState& state : textureUploadStates)
		{
			const rhi::TextureBarrier uploadEndBarrier{
				.texture = state.texture,
				.before = rhi::ResourceState::TransferDst,
				.after = rhi::ResourceState::ShaderRead,
				.range =
				{
					.aspect = rhi::TextureAspect::color,
					.baseMipLevel = 0,
					.levelCount = state.mipLevels,
					.baseArrayLayer = 0,
					.layerCount = 1,
				},
			};
			cmd.resourceBarrier(std::span{&uploadEndBarrier, 1}, {});
		}

		rhi::BufferHandle textureStagingBuffer = textureBatchUpload.releaseStagingBuffer();
		if (!textureStagingBuffer.isNull())
		{
			m_deviceState.m_device.rhiStagingBuffers.push_back(textureStagingBuffer);
		}
		const uint64_t meshStagingBytes = meshBatchUpload.capacityBytes();
		rhi::BufferHandle meshStagingBuffer = meshBatchUpload.releaseStagingBuffer();
		if (!meshStagingBuffer.isNull())
		{
			m_uploads.m_resourceBinding.mesh->deferStagingBuffer(meshStagingBuffer, meshStagingBytes);
		}

		const uint32_t gltfTextureBaseIndex = SceneTransfers::getGltfTextureBaseIndex();
		for (uint32_t textureIndex = 0; textureIndex < result.textures.size(); ++textureIndex)
		{
			if (!result.textures[textureIndex].isNull())
			{
				updateBindlessTexture(gltfTextureBaseIndex + textureIndex, result.textures[textureIndex]);
			}
		}

		result.transparentDistances.resize(result.transparentMeshIndices.size(), 0.0f);
		result.transparentSortDirty = true;
		rebuildShadowPackedBuffers(asset, result, cmd);
		return result;
	}

	void SceneAssetResources::initializeGltfUploadResult(const GltfModel& model, GltfUploadResult& outResult) const
	{
		outResult = {};
		outResult.meshes.resize(model.meshes.size(), kNullMeshHandle);
		outResult.materials.resize(model.materials.size(), kNullMaterialHandle);
		outResult.textures.resize(model.images.size(), kNullTextureHandle);
	}

	void SceneAssetResources::uploadGltfModelBatch(const GltfModel& model,
	                                        std::span<const uint32_t> textureIndices,
	                                        std::span<const uint32_t> materialIndices,
	                                        std::span<const uint32_t> meshIndices,
	                                        GltfUploadResult& ioResult,
	                                        rhi::CommandBuffer& cmd)
	{
		VKDEMO_CPU_SCOPE("Renderer.Device.UploadGltfBatch");
		if (ioResult.meshes.size() != model.meshes.size()
			|| ioResult.materials.size() != model.materials.size()
			|| ioResult.textures.size() != model.images.size())
		{
			initializeGltfUploadResult(model, ioResult);
		}

		struct PreparedGltfTextureUpload
		{
			uint32_t textureIndex{0u};
			const GltfImageData* rawImage{nullptr};
			Ktx2Loader::Ktx2Texture ktx{};
			std::filesystem::path ktxPath;
			rhi::TextureDesc textureDesc{};
			const uint8_t* source{nullptr};
			size_t sourceSize{0u};
			uint64_t alignment{1u};
			uint64_t sliceOffset{0u};
			uint32_t requestedMipLevels{1u};
			bool isKtx{false};
		};
		std::vector<PreparedGltfTextureUpload> preparedTextureUploads;
		preparedTextureUploads.reserve(textureIndices.size());
		uint64_t estimatedTextureUploadBytes = 0u;
		for (const uint32_t textureIndex : textureIndices)
		{
			if (textureIndex >= model.images.size() || !ioResult.textures[textureIndex].isNull())
			{
				continue;
			}
			const GltfImageData& imageData = model.images[textureIndex];
			if (!isUploadableGltfImage(imageData))
			{
				continue;
			}

			PreparedGltfTextureUpload prepared{};
			prepared.textureIndex = textureIndex;
			Ktx2Loader loader;
			const bool loadedKtx = tryLoadKtx2Texture(
				model, imageData, loader, prepared.ktx, &prepared.ktxPath);
			prepared.isKtx = loadedKtx && m_deviceState.m_runtime.device().isFormatSupported(
				prepared.ktx.format, rhi::FormatFeatureFlag::sampledImage);
			if (loadedKtx && !prepared.isKtx)
			{
				LOGW("Unsupported KTX2 format %s for %s; validating the raw fallback before upload",
				     formatDisplayName(prepared.ktx.format), prepared.ktxPath.string().c_str());
			}
			prepared.rawImage = prepared.isKtx ? nullptr : findRawImageFallback(model, imageData);
			if (!prepared.isKtx && prepared.rawImage == nullptr)
			{
				LOGW("Skipping glTF KTX2 texture without a raw image fallback: uri=%s path=%s reason=%s",
				     imageData.uri.empty() ? "<embedded>" : imageData.uri.c_str(),
				     prepared.ktxPath.empty() ? "<none>" : prepared.ktxPath.string().c_str(),
				     loader.getLastError().empty() ? "unsupported or missing KTX2" : loader.getLastError().c_str());
				continue;
			}

			prepared.alignment = prepared.isKtx ? 16u : 4u;
			if (prepared.isKtx)
			{
				prepared.source = prepared.ktx.data.data();
				prepared.sourceSize = prepared.ktx.data.size();
				prepared.requestedMipLevels = std::max(prepared.ktx.mipLevels, 1u);
				prepared.textureDesc = {
					.dimension = rhi::TextureDimension::e2D,
					.format = prepared.ktx.format,
					.usage = rhi::TextureUsageFlags::sampled | rhi::TextureUsageFlags::transferDst,
					.extent = {prepared.ktx.width, prepared.ktx.height, 1u},
					.mipLevels = prepared.requestedMipLevels,
					.arrayLayers = 1u,
					.debugName = "GltfTexture",
				};
			}
			else
			{
				prepared.source = prepared.rawImage->pixels.data();
				prepared.sourceSize = prepared.rawImage->pixels.size();
				const uint32_t width = static_cast<uint32_t>(prepared.rawImage->width);
				const uint32_t height = static_cast<uint32_t>(prepared.rawImage->height);
				prepared.requestedMipLevels = MipmapGenerator::calculateMipLevelCount(width, height);
				prepared.textureDesc = {
					.dimension = rhi::TextureDimension::e2D,
					.format = imageData.isSrgb
						? rhi::TextureFormat::rgba8Srgb
						: rhi::TextureFormat::rgba8Unorm,
					.usage = rhi::TextureUsageFlags::sampled | rhi::TextureUsageFlags::transferDst,
					.extent = {width, height, 1u},
					.mipLevels = 1u,
					.arrayLayers = 1u,
					.debugName = "GltfTexture",
				};
			}

			uint64_t sliceEnd = 0u;
			if (!tryAlignUpU64(estimatedTextureUploadBytes, prepared.alignment, prepared.sliceOffset) ||
				!tryAddU64(prepared.sliceOffset, prepared.sourceSize, sliceEnd))
			{
				LOGE("Rejecting glTF texture %u before RHI effects: aggregate texture staging layout overflow",
				     textureIndex);
				continue;
			}
			std::string footprintError;
			const bool footprintValid = prepared.isKtx
				? validateKtxTextureUpload(
					prepared.ktx, prepared.textureDesc, prepared.sliceOffset, sliceEnd, footprintError)
				: validateRawRgba8TextureUpload(
					prepared.textureDesc, prepared.sourceSize, prepared.sliceOffset, sliceEnd, footprintError);
			if (!footprintValid)
			{
				LOGE("Rejecting glTF texture before RHI effects: texture=%u uri=%s reason=%s",
				     textureIndex,
				     imageData.uri.empty() ? "<embedded>" : imageData.uri.c_str(),
				     footprintError.c_str());
				continue;
			}
			estimatedTextureUploadBytes = sliceEnd;
			preparedTextureUploads.push_back(std::move(prepared));
		}

		BatchUploadContext textureBatchUpload;
		const uint64_t estimatedMeshUploadBytes = computeSelectedMeshUploadSize(model, meshIndices);
		uint64_t estimatedBatchUploadBytes = 0u;
		if (!tryAddU64(estimatedTextureUploadBytes, estimatedMeshUploadBytes, estimatedBatchUploadBytes))
		{
			LOGE("Rejecting glTF upload batch before RHI effects: combined staging size overflow");
			return;
		}
		const TextureUploadDiagnostics textureDiagnostics = gatherTextureUploadDiagnostics(model, textureIndices);
		LOGI(
			"glTF upload batch: textures=%zu materials=%zu meshes=%zu textureBytes=%llu meshBytes=%llu totalBytes=%llu mipGenTextures=%u maxTexture=%ux%u",
			textureIndices.size(),
			materialIndices.size(),
			meshIndices.size(),
			static_cast<unsigned long long>(estimatedTextureUploadBytes),
			static_cast<unsigned long long>(estimatedMeshUploadBytes),
			static_cast<unsigned long long>(estimatedBatchUploadBytes),
			textureDiagnostics.mipGenerationCount,
			textureDiagnostics.maxWidth,
			textureDiagnostics.maxHeight);
		for (const PreparedGltfTextureUpload& prepared : preparedTextureUploads)
		{
			const GltfImageData& imageData = model.images[prepared.textureIndex];
			LOGI("  glTF texture[%u]: uri=%s size=%ux%u pixels=%zu ktx2=%d mipLevels=%u",
			     prepared.textureIndex,
			     imageData.uri.empty() ? "<embedded>" : imageData.uri.c_str(),
			     prepared.textureDesc.extent.width,
			     prepared.textureDesc.extent.height,
			     imageData.pixels.size(),
			     prepared.isKtx ? 1 : 0,
			     prepared.requestedMipLevels);
		}
		struct PendingTextureUploadState
		{
			rhi::TextureHandle texture{};
			uint32_t mipLevels{1};
		};

		textureBatchUpload.init(m_deviceState.m_runtime.device(), static_cast<uint64_t>(estimatedTextureUploadBytes));
		std::vector<PendingTextureUploadState> textureUploadStates;
		BatchUploadContext meshBatchUpload;
		meshBatchUpload.init(m_deviceState.m_runtime.device(), static_cast<uint64_t>(estimatedMeshUploadBytes));

		uint64_t selectedVertexBytes = 0;
		uint64_t selectedIndexBytes = 0;
		for (const uint32_t meshIndex : meshIndices)
		{
			if (meshIndex >= model.meshes.size() || !ioResult.meshes[meshIndex].isNull())
			{
				continue;
			}

			const GltfMeshData& meshData = model.meshes[meshIndex];
			selectedVertexBytes += static_cast<uint64_t>(meshData.positions.size() / 3u) * 48ull;
			selectedIndexBytes += static_cast<uint64_t>(meshData.indices.size()) * sizeof(uint32_t);
		}
		ASSERT(m_uploads.m_resourceBinding.mesh != nullptr,
		       "SceneTransfers::uploadGltfModelBatch requires an installed mesh resource binding");
		m_uploads.m_resourceBinding.mesh->reserve(selectedVertexBytes, selectedIndexBytes, cmd);

		for (PreparedGltfTextureUpload& prepared : preparedTextureUploads)
		{
			const uint32_t textureIndex = prepared.textureIndex;
			if (!ioResult.textures[textureIndex].isNull())
			{
				continue;
			}
			const rhi::TextureFormat rhiFormat = prepared.textureDesc.format;
			const uint32_t width = prepared.textureDesc.extent.width;
			const uint32_t height = prepared.textureDesc.extent.height;
			const uint32_t mipLevels = prepared.textureDesc.mipLevels;
			const rhi::TextureHandle imageHandle = m_deviceState.m_runtime.device().createTexture(prepared.textureDesc);
			const rhi::TextureSubresourceRange imageRange{
				.aspect = rhi::TextureAspect::color,
				.baseMipLevel = 0,
				.levelCount = mipLevels,
				.baseArrayLayer = 0,
				.layerCount = 1,
			};
			const rhi::TextureBarrier uploadBeginBarrier{
				.texture = imageHandle,
				.before = rhi::ResourceState::Undefined,
				.after = rhi::ResourceState::TransferDst,
				.range = imageRange,
			};
			cmd.resourceBarrier(std::span{&uploadBeginBarrier, 1}, {});
			textureUploadStates.push_back(PendingTextureUploadState{.texture = imageHandle, .mipLevels = mipLevels});

			const BatchUploadContext::Slice slice = textureBatchUpload.allocate(
				prepared.sourceSize, prepared.alignment);
			ASSERT(slice.offset == prepared.sliceOffset,
			       "glTF texture staging layout changed after preflight");
			std::memcpy(slice.cpuPtr, prepared.source, prepared.sourceSize);
			if (prepared.isKtx)
			{
				for (uint32_t mip = 0; mip < mipLevels; ++mip)
				{
					const rhi::BufferTextureCopyDesc region{
						.bufferOffset = prepared.ktx.mipOffsets[mip],
						.texture = imageHandle,
						.aspect = rhi::TextureAspect::color,
						.mipLevel = mip,
						.baseArrayLayer = 0,
						.layerCount = 1,
						.width = textureMipExtent(width, mip),
						.height = textureMipExtent(height, mip),
						.depth = 1,
					};
					const TextureUploadValidationResult recorded = textureBatchUpload.recordTextureUpload(
						slice, imageHandle, prepared.textureDesc, region);
					ASSERT(recorded.valid(), "Preflighted glTF KTX mip changed before command recording");
				}
			}
			else
			{
				const TextureUploadValidationResult recorded = textureBatchUpload.recordTextureUpload(
					slice,
					imageHandle,
					prepared.textureDesc,
					rhi::BufferTextureCopyDesc{
						.texture = imageHandle,
						.aspect = rhi::TextureAspect::color,
						.mipLevel = 0,
						.baseArrayLayer = 0,
						.layerCount = 1,
						.width = width,
						.height = height,
						.depth = 1,
					});
				ASSERT(recorded.valid(), "Preflighted glTF RGBA8 upload changed before command recording");

				// Temporary validation path: keep raw glTF texture uploads at base mip only
				// so we can isolate device-loss issues from the runtime mip-generation chain.
				if (prepared.requestedMipLevels > 1)
				{
					LOGI(
						"Skipping runtime mip generation for raw glTF texture: uri=%s size=%ux%u requestedMipLevels=%u",
						prepared.rawImage->uri.empty() ? "<embedded>" : prepared.rawImage->uri.c_str(),
						width,
						height,
						prepared.requestedMipLevels);
				}
			}

			const rhi::TextureViewHandle imageViewHandle = m_deviceState.m_runtime.device().createTextureView(rhi::TextureViewCreateDesc{
				.image = imageHandle,
				.format = rhiFormat,
				.viewType = rhi::ImageViewType::e2D,
				.aspect = rhi::TextureAspect::color,
				.levelCount = mipLevels,
				.layerCount = 1,
			});

			ioResult.textures[textureIndex] = m_materials->texturePool.emplace(MaterialResources::TextureRecord{
				.hot =
				{
					.runtimeKind = MaterialResources::TextureRuntimeKind::materialSampled,
					.sampledViewHandle = imageViewHandle,
				},
				.cold =
				{
					.ownedTexture = imageHandle,
					.ownedTextureView = imageViewHandle,
					.sourceExtent = {width, height},
					.mipLevels = mipLevels,
				},
			});
		}

		for (const uint32_t materialIndex : materialIndices)
		{
			if (materialIndex >= model.materials.size() || !ioResult.materials[materialIndex].isNull())
			{
				continue;
			}

			const auto& matData = model.materials[materialIndex];
			MaterialResources::MaterialRecord record;

			if (matData.baseColorTexture >= 0 && static_cast<size_t>(matData.baseColorTexture) < ioResult.textures.
				size())
			{
				record.baseColorTexture = ioResult.textures[matData.baseColorTexture];

			}
			if (matData.metallicRoughnessTexture >= 0 && static_cast<size_t>(matData.metallicRoughnessTexture) <
				ioResult.textures.size())
			{
				record.metallicRoughnessTexture = ioResult.textures[matData.metallicRoughnessTexture];
			}
			if (matData.normalTexture >= 0 && static_cast<size_t>(matData.normalTexture) < ioResult.textures.size())
			{
				record.normalTexture = ioResult.textures[matData.normalTexture];
			}
			if (matData.occlusionTexture >= 0 && static_cast<size_t>(matData.occlusionTexture) < ioResult.textures.
				size())
			{
				record.occlusionTexture = ioResult.textures[matData.occlusionTexture];
			}
			if (matData.emissiveTexture >= 0 && static_cast<size_t>(matData.emissiveTexture) < ioResult.textures.size())
			{
				record.emissiveTexture = ioResult.textures[matData.emissiveTexture];
			}

			record.baseColorFactor = matData.baseColorFactor;
			record.metallicFactor = matData.metallicFactor;
			record.roughnessFactor = matData.roughnessFactor;
			record.normalScale = matData.normalScale;
			record.occlusionStrength = matData.occlusionStrength;
			record.transmissionFactor = matData.transmissionFactor;
			record.layers = matData.layers;
			record.emissiveFactor = matData.emissiveFactor;
			record.alphaMode = matData.alphaMode;
			record.alphaCutoff = matData.alphaCutoff;
			record.doubleSided = matData.doubleSided;
			record.descriptorIndex = static_cast<rhi::ResourceIndex>(materialIndex);
			record.debugName = matData.name.empty() ? "gltf-material" : matData.name.c_str();

			ioResult.materials[materialIndex] = m_materials->materialPool.emplace(std::move(record));
		}

		for (const uint32_t meshIndex : meshIndices)
		{
			if (meshIndex >= model.meshes.size() || !ioResult.meshes[meshIndex].isNull())
			{
				continue;
			}

			const GltfMeshData& meshData = model.meshes[meshIndex];
			MeshHandle meshHandle = m_uploads.m_resourceBinding.mesh->uploadMesh(meshData, cmd, &meshBatchUpload);
			if (meshHandle.isNull())
			{
				continue;
			}

			ioResult.meshes[meshIndex] = meshHandle;

			if (meshData.materialIndex >= 0 && meshData.materialIndex < static_cast<int>(model.materials.size()))
			{
				const auto& matData = model.materials[meshData.materialIndex];
				m_uploads.m_resourceBinding.mesh->setMeshAlphaMode(meshHandle, matData.alphaMode, matData.alphaCutoff);
				m_uploads.m_resourceBinding.mesh->setMeshMaterialData(meshHandle,
				                               matData.baseColorFactor,
				                               matData.baseColorTexture >= 0
					                               ? static_cast<int32_t>(SceneTransfers::getGltfTextureBaseIndex() + matData.
						                               baseColorTexture)
					                               : -1,
				                               matData.normalTexture >= 0
					                               ? static_cast<int32_t>(SceneTransfers::getGltfTextureBaseIndex() + matData.
						                               normalTexture)
					                               : -1,
				                               matData.metallicRoughnessTexture >= 0
					                               ? static_cast<int32_t>(SceneTransfers::getGltfTextureBaseIndex() + matData.
						                               metallicRoughnessTexture)
					                               : -1,
				                               matData.occlusionTexture >= 0
					                               ? static_cast<int32_t>(SceneTransfers::getGltfTextureBaseIndex() + matData.
						                               occlusionTexture)
					                               : -1,
				                               matData.emissiveTexture >= 0
					                               ? static_cast<int32_t>(SceneTransfers::getGltfTextureBaseIndex() + matData.
						                               emissiveTexture)
					                               : -1,
				                               matData.metallicFactor,
				                               matData.roughnessFactor,
				                               matData.normalScale,
				                               matData.occlusionStrength,
				                               glm::vec4(matData.emissiveFactor, matData.transmissionFactor),
				                               gpuWorkflow(matData.materialWorkflow, matData.specularFactor, matData.doubleSided, matData.layers, matData.transmissionFactor));

				if (matData.alphaMode == shaderio::LAlphaOpaque)
				{
					ioResult.opaqueMeshIndices.push_back(meshIndex);
					ioResult.shadowCasterIndices.push_back(meshIndex);
				}
				else if (matData.alphaMode == shaderio::LAlphaMask)
				{
					ioResult.alphaTestMeshIndices.push_back(meshIndex);
					ioResult.shadowCasterIndices.push_back(meshIndex);
				}
				else
				{
					ioResult.transparentMeshIndices.push_back(meshIndex);
				}
			}
			else
			{
				ioResult.opaqueMeshIndices.push_back(meshIndex);
				ioResult.shadowCasterIndices.push_back(meshIndex);
			}
		}

		textureBatchUpload.executeUploads(cmd);
		meshBatchUpload.executeUploads(cmd);

		for (const PendingTextureUploadState& state : textureUploadStates)
		{
			const rhi::TextureBarrier uploadEndBarrier{
				.texture = state.texture,
				.before = rhi::ResourceState::TransferDst,
				.after = rhi::ResourceState::ShaderRead,
				.range =
				{
					.aspect = rhi::TextureAspect::color,
					.baseMipLevel = 0,
					.levelCount = state.mipLevels,
					.baseArrayLayer = 0,
					.layerCount = 1,
				},
			};
			cmd.resourceBarrier(std::span{&uploadEndBarrier, 1}, {});
		}

		rhi::BufferHandle textureStagingBuffer = textureBatchUpload.releaseStagingBuffer();
		if (!textureStagingBuffer.isNull())
		{
			m_deviceState.m_device.rhiStagingBuffers.push_back(textureStagingBuffer);
		}
		const uint64_t meshStagingBytes = meshBatchUpload.capacityBytes();
		rhi::BufferHandle meshStagingBuffer = meshBatchUpload.releaseStagingBuffer();
		if (!meshStagingBuffer.isNull())
		{
			m_uploads.m_resourceBinding.mesh->deferStagingBuffer(meshStagingBuffer, meshStagingBytes);
		}

		const uint32_t gltfTextureBaseIndex = RasterTypes::kDemoMaterialSlotCount;
		for (const uint32_t textureIndex : textureIndices)
		{
			if (textureIndex < ioResult.textures.size() && !ioResult.textures[textureIndex].isNull())
			{
				updateBindlessTexture(gltfTextureBaseIndex + textureIndex, ioResult.textures[textureIndex]);
			}
		}

		ioResult.transparentDistances.resize(ioResult.transparentMeshIndices.size(), 0.0f);
		ioResult.transparentSortDirty = true;
		rebuildShadowPackedBuffers(model, ioResult, cmd);
	}

	UploadBufferRecord SceneAssetResources::createShadowPackedUploadBuffer(rhi::CommandBuffer& cmd,
	                                                                std::span<const std::byte> data,
	                                                                rhi::BufferUsageFlags usage,
	                                                                const char* debugName)
	{
		if (data.empty())
		{
			return {};
		}

		const rhi::BufferHandle buffer = m_deviceState.m_runtime.device().createBuffer(rhi::BufferDesc{
			.size = static_cast<uint64_t>(data.size_bytes()),
			.usage = usage | rhi::BufferUsageFlags::transferDst | rhi::BufferUsageFlags::shaderDeviceAddress,
			.memoryUsage = rhi::MemoryUsage::gpuOnly,
			.allowGpuAddress = true,
			.debugName = debugName,
		});

		BatchUploadContext upload;
		upload.init(m_deviceState.m_runtime.device(), static_cast<uint64_t>(data.size_bytes()));
		const BatchUploadContext::Slice slice = upload.allocate(static_cast<uint64_t>(data.size_bytes()), 16);
		std::memcpy(slice.cpuPtr, data.data(), data.size_bytes());
		upload.recordBufferUpload(slice, buffer, 0, static_cast<uint64_t>(data.size_bytes()));
		upload.executeUploads(cmd);

		rhi::BufferHandle staging = upload.releaseStagingBuffer();
		if (!staging.isNull())
		{
			m_deviceState.m_device.rhiStagingBuffers.push_back(staging);
		}

		const rhi::GpuPtr address = m_deviceState.m_runtime.device().getBufferGpuAddress(buffer);
		return UploadBufferRecord{
			.buffer = buffer,
			.address = address,
		};
	}

	void SceneAssetResources::rebuildShadowPackedBuffers(const GltfModel& model, GltfUploadResult& result,
	                                              rhi::CommandBuffer& cmd)
	{
		if (!result.shadowPackedVertexBuffer.buffer.isNull() || !result.shadowPackedIndexBuffer.buffer.isNull())
		{
			m_deviceState.waitForAllFrameSlots();
		}
		destroyUploadBufferRecord(m_deviceState.m_runtime.devicePtr(), result.shadowPackedVertexBuffer);
		destroyUploadBufferRecord(m_deviceState.m_runtime.devicePtr(), result.shadowPackedIndexBuffer);
		result.shadowPackedMeshes.clear();

		if (result.shadowCasterIndices.empty())
		{
			return;
		}

		std::vector<uint8_t> packedVertexData;
		std::vector<uint32_t> packedIndexData;
		packedVertexData.reserve(result.shadowCasterIndices.size() * 48u * 64u);

		for (const size_t meshIndex : result.shadowCasterIndices)
		{
			if (meshIndex >= model.meshes.size())
			{
				continue;
			}

			const GltfMeshData& meshData = model.meshes[meshIndex];
			if (meshData.positions.empty() || meshData.indices.empty())
			{
				continue;
			}
			const MeshRecord* meshRecord = (meshIndex < result.meshes.size() && m_uploads.m_resourceBinding.mesh != nullptr)
				                               ? m_uploads.m_resourceBinding.mesh->tryGet(result.meshes[meshIndex])
				                               : nullptr;

			const uint32_t vertexCount = static_cast<uint32_t>(meshData.positions.size() / 3u);
			const uint32_t vertexBase = static_cast<uint32_t>(packedVertexData.size() / 48u);
			const uint32_t firstIndex = static_cast<uint32_t>(packedIndexData.size());

			packedVertexData.resize(packedVertexData.size() + static_cast<size_t>(vertexCount) * 48u);
			for (uint32_t vertexIndex = 0; vertexIndex < vertexCount; ++vertexIndex)
			{
				float* dst = reinterpret_cast<float*>(packedVertexData.data() + (static_cast<size_t>(vertexBase) +
					vertexIndex) * 48u);

				dst[0] = meshData.positions[vertexIndex * 3u + 0u];
				dst[1] = meshData.positions[vertexIndex * 3u + 1u];
				dst[2] = meshData.positions[vertexIndex * 3u + 2u];

				if (!meshData.normals.empty())
				{
					dst[3] = meshData.normals[vertexIndex * 3u + 0u];
					dst[4] = meshData.normals[vertexIndex * 3u + 1u];
					dst[5] = meshData.normals[vertexIndex * 3u + 2u];
				}
				else
				{
					dst[3] = 0.0f;
					dst[4] = 1.0f;
					dst[5] = 0.0f;
				}

				if (!meshData.texCoords.empty())
				{
					dst[6] = meshData.texCoords[vertexIndex * 2u + 0u];
					dst[7] = meshData.texCoords[vertexIndex * 2u + 1u];
				}
				else
				{
					dst[6] = 0.0f;
					dst[7] = 0.0f;
				}

				if (!meshData.tangents.empty())
				{
					dst[8] = meshData.tangents[vertexIndex * 4u + 0u];
					dst[9] = meshData.tangents[vertexIndex * 4u + 1u];
					dst[10] = meshData.tangents[vertexIndex * 4u + 2u];
					dst[11] = meshData.tangents[vertexIndex * 4u + 3u];
				}
				else
				{
					dst[8] = 1.0f;
					dst[9] = 0.0f;
					dst[10] = 0.0f;
					dst[11] = 1.0f;
				}
			}

			for (uint32_t index : meshData.indices)
			{
				packedIndexData.push_back(vertexBase + index);
			}

			result.shadowPackedMeshes.push_back(ShadowPackedMesh{
				.meshIndex = meshIndex,
				.drawRecordIndex = UINT32_MAX,
				.indexCount = static_cast<uint32_t>(meshData.indices.size()),
				.firstIndex = firstIndex,
				.vertexOffset = 0,
				.boundsSphere = meshRecord != nullptr
					                ? glm::vec4(meshRecord->worldBoundsCenter, meshRecord->worldBoundsRadius)
					                : glm::vec4(0.0f),
				.drawData = meshRecord != nullptr ? buildShadowDrawUniforms(*meshRecord) : shaderio::DrawUniforms{},
			});
		}

		if (result.shadowPackedMeshes.empty())
		{
			return;
		}
		partitionShadowPackedMeshes(result.shadowPackedMeshes);

		const std::span<const std::byte> packedVertexBytes(reinterpret_cast<const std::byte*>(packedVertexData.data()),
		                                                   packedVertexData.size());
		const std::span<const std::byte> packedIndexBytes(reinterpret_cast<const std::byte*>(packedIndexData.data()),
		                                                  packedIndexData.size() * sizeof(uint32_t));

		result.shadowPackedVertexBuffer =
			createShadowPackedUploadBuffer(cmd, packedVertexBytes, rhi::BufferUsageFlags::vertex,
			                               "ShadowPackedVertexBuffer");
		result.shadowPackedIndexBuffer =
			createShadowPackedUploadBuffer(cmd, packedIndexBytes, rhi::BufferUsageFlags::index,
			                               "ShadowPackedIndexBuffer");
	}

	void SceneAssetResources::rebuildShadowPackedBuffers(const SceneAsset& asset, SceneUploadResult& result,
	                                              rhi::CommandBuffer& cmd)
	{
		if (!result.shadowPackedVertexBuffer.buffer.isNull() || !result.shadowPackedIndexBuffer.buffer.isNull())
		{
			m_deviceState.waitForAllFrameSlots();
		}
		destroyUploadBufferRecord(m_deviceState.m_runtime.devicePtr(), result.shadowPackedVertexBuffer);
		destroyUploadBufferRecord(m_deviceState.m_runtime.devicePtr(), result.shadowPackedIndexBuffer);
		result.shadowPackedMeshes.clear();

		if (result.shadowCasterDrawIndices.empty() && result.shadowCasterIndices.empty())
		{
			return;
		}

		std::vector<uint8_t> packedVertexData;
		std::vector<uint32_t> packedIndexData;

		const auto appendPackedMesh = [&](size_t meshIndex,
		                                  uint32_t drawRecordIndex,
		                                  const glm::vec4& boundsSphere,
		                                  const shaderio::DrawUniforms& drawData)
		{
			if (meshIndex >= asset.meshes.size())
			{
				return;
			}

			const SceneMesh& mesh = asset.meshes[meshIndex];
			const size_t vertexByteOffset = mesh.vertexOffset;
			const size_t vertexByteSize = static_cast<size_t>(mesh.vertexCount) * 48u;
			const size_t indexByteOffset = mesh.indexOffset;
			const size_t indexByteSize = static_cast<size_t>(mesh.indexCount) * sizeof(uint32_t);
			if (vertexByteOffset + vertexByteSize > asset.vertexPayload.size()
				|| indexByteOffset + indexByteSize > asset.indexPayload.size())
			{
				return;
			}

			const uint32_t vertexBase = static_cast<uint32_t>(packedVertexData.size() / 48u);
			const uint32_t firstIndex = static_cast<uint32_t>(packedIndexData.size());
			packedVertexData.insert(packedVertexData.end(),
			                        asset.vertexPayload.begin() + static_cast<ptrdiff_t>(vertexByteOffset),
			                        asset.vertexPayload.begin() + static_cast<ptrdiff_t>(vertexByteOffset +
				                        vertexByteSize));

			const uint32_t* sourceIndices = reinterpret_cast<const uint32_t*>(asset.indexPayload.data() +
				indexByteOffset);
			for (uint32_t index = 0; index < mesh.indexCount; ++index)
			{
				packedIndexData.push_back(vertexBase + sourceIndices[index]);
			}

			result.shadowPackedMeshes.push_back(ShadowPackedMesh{
				.dynamicShadowCaster = mesh.dynamicShadowCaster || mesh.skinned,
				.meshIndex = meshIndex,
				.drawRecordIndex = drawRecordIndex,
				.indexCount = mesh.indexCount,
				.firstIndex = firstIndex,
				.vertexOffset = 0,
				.boundsSphere = boundsSphere,
				.drawData = drawData,
			});
		};

		if (!result.shadowCasterDrawIndices.empty())
		{
			for (const size_t drawRecordIndex : result.shadowCasterDrawIndices)
			{
				if (drawRecordIndex >= result.drawRecords.size() || drawRecordIndex > UINT32_MAX)
				{
					continue;
				}

				const SceneUploadResult::SceneDrawRecord& drawRecord = result.drawRecords[drawRecordIndex];
				if (drawRecord.meshIndex >= result.meshes.size())
				{
					continue;
				}

				const MeshRecord* meshRecord = nullptr;
				if (meshRecord == nullptr && m_uploads.m_resourceBinding.mesh != nullptr)
				{
					meshRecord = m_uploads.m_resourceBinding.mesh->tryGet(drawRecord.meshHandle);
				}
				if (meshRecord == nullptr)
				{
					continue;
				}

				const glm::vec4 boundsSphere = drawRecord.boundsSphere.w > 0.0f
					                               ? drawRecord.boundsSphere
					                               : computeBoundsSphere(*meshRecord, drawRecord.worldTransform);
				shaderio::DrawUniforms shadowDrawData = buildInstanceShadowDrawUniforms(*meshRecord, drawRecord);
				if (!drawRecord.materialHandle.isNull())
				{
					const RasterTypes::MaterialTextureIndices matTex =
						getMaterialTextureIndices(drawRecord.materialHandle, &result);
					shadowDrawData.baseColorTextureIndex = matTex.baseColor;
					shadowDrawData.baseColorFactor = getMaterialBaseColorFactor(drawRecord.materialHandle);
				}
				appendPackedMesh(
					drawRecord.meshIndex,
					static_cast<uint32_t>(drawRecordIndex),
					boundsSphere, shadowDrawData);
			}
		}
		else
		{
			for (const size_t meshIndex : result.shadowCasterIndices)
			{
				if (meshIndex >= result.meshes.size())
				{
					continue;
				}

				const MeshRecord* meshRecord = m_uploads.m_resourceBinding.mesh != nullptr
					                               ? m_uploads.m_resourceBinding.mesh->tryGet(result.meshes[meshIndex])
					                               : nullptr;
				if (meshRecord == nullptr)
				{
					continue;
				}

				appendPackedMesh(meshIndex,
				                 UINT32_MAX,
				                 glm::vec4(meshRecord->worldBoundsCenter, meshRecord->worldBoundsRadius),
				                 buildShadowDrawUniforms(*meshRecord));
			}
		}

		if (result.shadowPackedMeshes.empty())
		{
			return;
		}
		partitionShadowPackedMeshes(result.shadowPackedMeshes);

		const std::span<const std::byte> packedVertexBytes(reinterpret_cast<const std::byte*>(packedVertexData.data()),
		                                                   packedVertexData.size());
		const std::span<const std::byte> packedIndexBytes(reinterpret_cast<const std::byte*>(packedIndexData.data()),
		                                                  packedIndexData.size() * sizeof(uint32_t));

		result.shadowPackedVertexBuffer =
			createShadowPackedUploadBuffer(cmd, packedVertexBytes, rhi::BufferUsageFlags::vertex,
			                               "SceneShadowPackedVertexBuffer");
		result.shadowPackedIndexBuffer =
			createShadowPackedUploadBuffer(cmd, packedIndexBytes, rhi::BufferUsageFlags::index,
			                               "SceneShadowPackedIndexBuffer");
	}

	void SceneAssetResources::destroyGltfResources(const GltfUploadResult& result)
	{
		VKDEMO_CPU_SCOPE("Renderer.Device.DestroyGltfResources");
		const uint32_t gltfTextureBaseIndex = SceneTransfers::getGltfTextureBaseIndex();

		destroyUploadBufferRecord(m_deviceState.m_runtime.devicePtr(), result.shadowPackedVertexBuffer);
		destroyUploadBufferRecord(m_deviceState.m_runtime.devicePtr(), result.shadowPackedIndexBuffer);

		// Destroy meshes
		if (m_uploads.m_resourceBinding.mesh != nullptr)
		{
			for (MeshHandle handle : result.meshes)
			{
				m_uploads.m_resourceBinding.mesh->destroyMesh(handle);
			}
		}

		// Destroy materials
		for (MaterialHandle handle : result.materials)
		{
			m_materials->materialPool.destroy(handle);
		}

		// Destroy textures
		for (size_t textureIndex = 0; textureIndex < result.textures.size(); ++textureIndex)
		{
			invalidateBindlessTexture(gltfTextureBaseIndex + static_cast<uint32_t>(textureIndex));
			TextureHandle handle = result.textures[textureIndex];
			const MaterialResources::TextureColdData* cold = tryGetTextureCold(handle);
			if (cold != nullptr)
			{
				if (!cold->ownedTextureView.isNull())
				{
					m_deviceState.m_runtime.device().destroyTextureView(cold->ownedTextureView);
				}
				if (!cold->ownedTexture.isNull())
				{
					m_deviceState.m_runtime.device().destroyTexture(cold->ownedTexture);
				}
			}
			m_materials->texturePool.destroy(handle);
		}
	}


	RasterTypes::ViewportTextureRef SceneAssetResources::resolveViewportTexture(TextureHandle handle) const
	{
		const MaterialResources::TextureHotData* textureHot = tryGetTextureHot(handle);
		if (textureHot == nullptr)
		{
			LOGW("SceneTransfers::resolveViewportTexture rejected stale/invalid texture handle (index=%u generation=%u)",
			     handle.index,
			     handle.generation);
			return {};
		}

		if (textureHot->runtimeKind == MaterialResources::TextureRuntimeKind::viewportAttachment)
		{
			return {RasterTypes::ViewportTextureRef::Kind::viewportAttachment, textureHot->viewportAttachmentIndex};
		}

		if (textureHot->runtimeKind == MaterialResources::TextureRuntimeKind::outputTexture)
		{
			return {RasterTypes::ViewportTextureRef::Kind::outputTexture, 0u};
		}

		return {};
	}

	MaterialHandle SceneAssetResources::getMaterialHandle(uint32_t slot) const
	{
		if (slot < RasterTypes::kDemoMaterialSlotCount)
		{
			return m_materials->sampleMaterials[slot];
		}
		return kNullMaterialHandle;
	}

	bool SceneAssetResources::setRuntimeMaterialFactors(MaterialHandle handle, glm::vec4 baseColor,
	                                                   float metallic, float roughness, const glm::vec3* emissive, bool validateOnly)
	{
		auto* material = m_materials->materialPool.tryGet(handle);
		// Opacity changes also affect packed shadows and require a full publication.
		if (!material || material->baseColorFactor.w != baseColor.w)
			return false;
		if (!validateOnly)
		{
			material->baseColorFactor = baseColor;
			material->metallicFactor = metallic;
			material->roughnessFactor = roughness;
			if (emissive) material->emissiveFactor = *emissive;
		}
		return true;
	}

	bool SceneTransfers::setRuntimeMaterialFactors(MaterialHandle handle, glm::vec4 baseColor,
	                                            float metallic, float roughness, const glm::vec3* emissive, bool validateOnly)
	{
		return m_sceneAssets->setRuntimeMaterialFactors(handle, baseColor, metallic, roughness, emissive, validateOnly);
	}

	glm::vec4 SceneAssetResources::getMaterialBaseColorFactor(MaterialHandle handle) const
	{
		const MaterialResources::MaterialRecord* material = tryGetMaterial(handle);
		if (material)
		{
			return material->baseColorFactor;
		}
		return glm::vec4(1.0f);
	}

	int32_t SceneAssetResources::getMaterialBaseColorTextureIndex(MaterialHandle materialHandle,
	                                                       const GltfUploadResult* gltfModel) const
	{
		if (!gltfModel)
		{
			return -1;
		}

		const MaterialResources::MaterialRecord* material = tryGetMaterial(materialHandle);
		if (!material || material->baseColorTexture.isNull())
		{
			return -1;
		}

		// Find texture index in gltfModel->textures
		uint32_t gltfTextureBaseIndex = SceneTransfers::getGltfTextureBaseIndex();
		for (size_t i = 0; i < gltfModel->textures.size(); ++i)
		{
			if (gltfModel->textures[i] == material->baseColorTexture)
			{
				const auto* cold=tryGetTextureCold(gltfModel->textures[i]);
                    return int32_t((gltfTextureBaseIndex+i)|(cold && cold->pageTable?virtualTextureBit:0u));
			}
		}

		return -1;
	}

	RasterTypes::MaterialTextureIndices SceneAssetResources::getMaterialTextureIndices(
		MaterialHandle materialHandle, const GltfUploadResult* gltfModel) const
	{
		RasterTypes::MaterialTextureIndices result;

		if (!gltfModel)
		{
			return result;
		}

		const MaterialResources::MaterialRecord* material = tryGetMaterial(materialHandle);
		if (!material)
		{
			return result;
		}

		// Fill PBR factors
		result.metallicFactor = material->metallicFactor;
		result.roughnessFactor = material->roughnessFactor;
		result.normalScale = material->normalScale;
		result.occlusionStrength = material->occlusionStrength;
		result.transmissionFactor = material->transmissionFactor;
        result.layers = material->layers;
        auto bindless = [&](int slot) {
            if(slot<0 || size_t(slot)>=gltfModel->textures.size())return -1;
            auto* cold=tryGetTextureCold(gltfModel->textures[slot]);
            return int((SceneTransfers::getGltfTextureBaseIndex()+slot)|(cold && cold->pageTable?virtualTextureBit:0u));
        };
        for(int k=0;k<4;++k)result.layers.maps[k]=bindless(result.layers.maps[k]);
        result.layers.coatNormal=bindless(result.layers.coatNormal);
		result.emissiveFactor = material->emissiveFactor;

		uint32_t gltfTextureBaseIndex = SceneTransfers::getGltfTextureBaseIndex();

		// Helper to find texture index
		auto findTextureIndex = [&](TextureHandle handle) -> int32_t
		{
			if (handle.isNull())
			{
				return -1;
			}
			for (size_t i = 0; i < gltfModel->textures.size(); ++i)
			{
				if (gltfModel->textures[i] == handle)
				{
					const auto* cold=tryGetTextureCold(gltfModel->textures[i]);
                    return int32_t((gltfTextureBaseIndex+i)|(cold && cold->pageTable?virtualTextureBit:0u));
				}
			}
			return -1;
		};

		result.baseColor = findTextureIndex(material->baseColorTexture);
		result.normal = findTextureIndex(material->normalTexture);
		result.metallicRoughness = findTextureIndex(material->metallicRoughnessTexture);
		result.occlusion = findTextureIndex(material->occlusionTexture);
		result.emissive = findTextureIndex(material->emissiveTexture);

		// Fill alpha properties
		result.alphaMode = material->alphaMode;
		result.alphaCutoff = material->alphaCutoff;

		return result;
	}

	void SceneAssetResources::updateBindlessTexture(uint32_t index, TextureHandle textureHandle)
	{
		const MaterialResources::TextureHotData* textureHot = tryGetTextureHot(textureHandle);
		if (!textureHot || textureHot->runtimeKind != MaterialResources::TextureRuntimeKind::materialSampled)
		{
			return;
		}

		m_materials->setTexture(index, textureHot->sampledViewHandle);
	}

	void SceneAssetResources::invalidateBindlessTexture(uint32_t index)
	{
		m_materials->invalidateTexture(index);
	}

	std::vector<rhi::ArgumentWrite> SceneAssetResources::buildWrites() const
	{
		// Resolve a safe placeholder view for invalid/stale slots so the GPU never samples a
		// destroyed view after scene switches or partial uploads.
		rhi::TextureViewHandle placeholderViewHandle{};
		if (const MaterialResources::MaterialRecord* placeholderMaterial = tryGetMaterial(
			m_materials->sampleMaterials[0]))
		{
			if (const MaterialResources::TextureHotData* placeholderTexture = tryGetTextureHot(
				placeholderMaterial->baseColorTexture))
			{
				placeholderViewHandle = placeholderTexture->sampledViewHandle;
			}
		}

		return m_materials->buildWrites(placeholderViewHandle, m_deviceState.m_backend == rhi::BackendType::metal);
	}

	SceneAssetResources::IblEnvironmentSource SceneAssetResources::loadIblEnvironment(
		const std::filesystem::path& environmentPath) const
	{
		IblEnvironmentSource source;
		Ktx2Loader loader;
		Ktx2Loader::Ktx2Texture ktxTexture;
		LOGI("SceneAssetResources::loadIblEnvironment: checking %s", environmentPath.string().c_str());
		if (!std::filesystem::exists(environmentPath))
		{
			source.status = "KTX2 environment not found: " + environmentPath.string();
			LOGW("%s", source.status.c_str());
			return source;
		}
		if (!loader.load(environmentPath, ktxTexture))
		{
			source.status = "Failed to load KTX2 environment: " + loader.getLastError();
			LOGW("%s", source.status.c_str());
			return source;
		}
		if (!m_deviceState.m_runtime.device().isFormatSupported(ktxTexture.format,
		                                                  rhi::FormatFeatureFlag::sampledImage))
		{
			source.status = "Unsupported IBL KTX2 format: " + std::string(
				formatDisplayName(ktxTexture.format));
			LOGW("%s", source.status.c_str());
			return source;
		}
		if (ktxTexture.width == 0 || ktxTexture.height == 0 || ktxTexture.data.empty())
		{
			source.status = "Invalid IBL KTX2 payload";
			LOGW("%s", source.status.c_str());
			return source;
		}
		LOGI("SceneAssetResources::loadIblEnvironment: loaded KTX2 payload");
		source.usable = true;
		source.format = ktxTexture.format;
		source.width = ktxTexture.width;
		source.height = ktxTexture.height;
		source.mipLevels = std::max(ktxTexture.mipLevels, 1u);
		source.estimatedBytes = static_cast<uint64_t>(ktxTexture.data.size());
		return source;
	}

	void SceneAssetResources::refreshEnvironment()
	{
		VKDEMO_CPU_SCOPE("Renderer.Device.CreateIBLResources");
		m_environmentPath = defaultEnvironmentPath().string();
		m_environment = loadIblEnvironment(m_environmentPath);
		if (!m_environment.usable)
		{
			return;
		}
		m_environment.status = "Loaded equirect HDR KTX2";
		LOGI("Loaded IBL environment %s (%ux%u, %u mips, %s, %.2f MiB)",
		     m_environmentPath.c_str(), m_environment.width, m_environment.height,
		     m_environment.mipLevels, formatDisplayName(m_environment.format),
		     static_cast<double>(m_environment.estimatedBytes) / (1024.0 * 1024.0));
	}


	// Legacy entry points share the same pools as transaction-aware scene lookups.


	SceneUploadResult SceneTransfers::commitSceneUploadPlan(const SceneAsset& asset, const SceneUploadPlan& plan,
	                                                      rhi::CommandBuffer& cmd)
	{
		return m_sceneAssets->commitSceneUploadPlan(asset, plan, cmd);
	}

	void SceneTransfers::initializeGltfUploadResult(const GltfModel& model, GltfUploadResult& outResult) const
	{
		m_sceneAssets->initializeGltfUploadResult(model, outResult);
	}

	void SceneTransfers::uploadGltfModelBatch(const GltfModel& model,
	                                        std::span<const uint32_t> textureIndices,
	                                        std::span<const uint32_t> materialIndices,
	                                        std::span<const uint32_t> meshIndices,
	                                        GltfUploadResult& ioResult,
	                                        rhi::CommandBuffer& cmd)
	{
		m_sceneAssets->uploadGltfModelBatch(model, textureIndices, materialIndices, meshIndices, ioResult, cmd);
	}

	void SceneTransfers::rebuildShadowPackedBuffers(const SceneAsset& asset, SceneUploadResult& result,
	                                              rhi::CommandBuffer& cmd)
	{
		m_sceneAssets->rebuildShadowPackedBuffers(asset, result, cmd);
	}

	void SceneTransfers::destroyGltfResources(const GltfUploadResult& result)
	{
		m_sceneAssets->destroyGltfResources(result);
	}


	RasterTypes::ViewportTextureRef SceneTransfers::resolveViewportTexture(TextureHandle handle) const
	{
		return m_sceneAssets->resolveViewportTexture(handle);
	}

	MaterialHandle SceneTransfers::getMaterialHandle(uint32_t slot) const
	{
		return m_sceneAssets->getMaterialHandle(slot);
	}

	glm::vec4 SceneTransfers::getMaterialBaseColorFactor(MaterialHandle handle) const
	{
		return m_sceneAssets->getMaterialBaseColorFactor(handle);
	}

	int32_t SceneTransfers::getMaterialBaseColorTextureIndex(MaterialHandle materialHandle,
	                                                       const GltfUploadResult* gltfModel) const
	{
		return m_sceneAssets->getMaterialBaseColorTextureIndex(materialHandle, gltfModel);
	}

	RasterTypes::MaterialTextureIndices SceneTransfers::getMaterialTextureIndices(
		MaterialHandle materialHandle, const GltfUploadResult* gltfModel) const
	{
		return m_sceneAssets->getMaterialTextureIndices(materialHandle, gltfModel);
	}

	void SceneTransfers::updateBindlessTexture(uint32_t index, TextureHandle textureHandle)
	{
		m_sceneAssets->updateBindlessTexture(index, textureHandle);
	}

	void SceneTransfers::invalidateBindlessTexture(uint32_t index)
	{
		m_sceneAssets->invalidateBindlessTexture(index);
	}

	rhi::SamplerHandle SceneTransfers::materialSampler() const
	{
		return m_sceneAssets->sampler();
	}
	RasterTypes::UploadedImageHandles SceneTransfers::uploadRawRgba8Image(rhi::CommandBuffer& cmd,
	                                                                    std::span<const uint8_t> rgba8Pixels,
	                                                                    uint32_t width,
	                                                                    uint32_t height,
	                                                                    const char* debugName)
	{
		ASSERT(debugName != nullptr, "Raw RGBA8 image must have a debug name");

		const uint32_t mipLevels = 1;
		const rhi::TextureDesc imageDesc{
			.dimension = rhi::TextureDimension::e2D,
			.format = rhi::TextureFormat::rgba8Unorm,
			.usage = rhi::TextureUsageFlags::sampled | rhi::TextureUsageFlags::transferDst |
				rhi::TextureUsageFlags::transferSrc,
			.extent = {width, height, 1},
			.mipLevels = mipLevels,
			.arrayLayers = 1,
			.debugName = debugName,
		};
		const rhi::BufferTextureCopyDesc uploadRegion{
			.aspect = rhi::TextureAspect::color,
			.mipLevel = 0,
			.baseArrayLayer = 0,
			.layerCount = 1,
			.width = width,
			.height = height,
			.depth = 1,
		};
		const uint64_t sourceBytes = static_cast<uint64_t>(rgba8Pixels.size_bytes());
		const TextureUploadValidationResult preflight = validateTextureUploadRegion(
			imageDesc, uploadRegion, 0u, sourceBytes, sourceBytes);
		if (!preflight.valid() || preflight.requiredBytes != sourceBytes)
		{
			LOGE("Rejecting raw RGBA8 image upload before RHI effects: reason=%s required=%llu source=%llu",
			     textureUploadValidationErrorName(preflight.error),
			     static_cast<unsigned long long>(preflight.requiredBytes),
			     static_cast<unsigned long long>(sourceBytes));
			return {};
		}

		const rhi::TextureHandle imageHandle = m_runtime.device().createTexture(imageDesc);
		const rhi::TextureSubresourceRange imageRange{
			.aspect = rhi::TextureAspect::color,
			.baseMipLevel = 0,
			.levelCount = mipLevels,
			.baseArrayLayer = 0,
			.layerCount = 1,
		};
		const rhi::TextureBarrier uploadBeginBarrier{
			.texture = imageHandle,
			.before = rhi::ResourceState::Undefined,
			.after = rhi::ResourceState::TransferDst,
			.range = imageRange,
		};
		cmd.resourceBarrier(std::span{&uploadBeginBarrier, 1}, {});

		BatchUploadContext upload;
		const std::span<const std::byte> dataSpan = std::as_bytes(rgba8Pixels);
		upload.init(m_runtime.device(), static_cast<uint64_t>(dataSpan.size_bytes()));
		const BatchUploadContext::Slice slice = upload.allocate(static_cast<uint64_t>(dataSpan.size_bytes()), 4);
		std::memcpy(slice.cpuPtr, dataSpan.data(), dataSpan.size_bytes());
		const TextureUploadValidationResult recorded = upload.recordTextureUpload(
			slice, imageHandle, imageDesc, uploadRegion);
		ASSERT(recorded.valid(), "Preflighted raw RGBA8 upload changed before command recording");
		upload.executeUploads(cmd);

		const rhi::TextureBarrier uploadEndBarrier{
			.texture = imageHandle,
			.before = rhi::ResourceState::TransferDst,
			.after = rhi::ResourceState::ShaderRead,
			.range = imageRange,
		};
		cmd.resourceBarrier(std::span{&uploadEndBarrier, 1}, {});

		rhi::BufferHandle staging = upload.releaseStagingBuffer();
		if (!staging.isNull())
		{
			m_state.m_device.rhiStagingBuffers.push_back(staging);
		}

		const rhi::TextureViewHandle viewHandle = m_runtime.device().createTextureView(rhi::TextureViewCreateDesc{
			.image = imageHandle,
			.format = rhi::TextureFormat::rgba8Unorm,
			.viewType = rhi::ImageViewType::e2D,
			.aspect = rhi::TextureAspect::color,
			.levelCount = mipLevels,
			.layerCount = 1,
			.debugName = debugName,
		});

		return UploadedImageHandles{
			.texture = imageHandle,
			.view = viewHandle,
			.width = width,
			.height = height,
		};
	}

} // namespace demo
