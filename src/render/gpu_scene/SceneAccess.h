#pragma once
#include "../frame/FrameOperations.h"
#include "../renderer/RendererCapabilities.h"

namespace demo
{
	class SessionSceneUpload final : public ISceneUpload
	{
		IndirectLighting& m_gi;
		SceneUpdates& m_sceneService;

	public:
		explicit SessionSceneUpload(IndirectLighting& gi, SceneUpdates& scene) : m_gi(gi), m_sceneService(scene)
		{}

        const SceneUploadResult* frontierBinding() const override {return &m_sceneService.m_scene.upload.storage;}
        bool frontierRays(FrontierRayInput& out) override {return m_gi.frontierRays(out);}
        rhi::Device* frontierDevice() override {return &m_sceneService.m_submission.getRHIDevice();}
        std::span<const shaderio::GPUCullObject> frontierObjects() const override {
            return m_sceneService.m_geometryFeature.meshletCullObjectsCpu;
        }
        rhi::TextureHandle frontierTexture(uint32_t i) const override {
            return m_sceneService.m_assets.physicalTexture(frontierBinding()->textures.at(i));
        }
        void frontierMaterialChanged() override {m_sceneService.advanceShadowContentVersion();}
        void bindTextureFeedback(rhi::BufferHandle feedback) override {
            auto& s=m_sceneService;
            s.m_assets.bindTextureFeedback(feedback);
            s.m_data.m_textureFeedback=s.m_assets.textureFeedback();
            s.m_data.m_virtualTextures=!feedback.isNull();
        }
        void bindFrontierPages(const FrontierPageDraws& pages) override {
            auto& geometry=m_sceneService.m_geometryFeature;
            if(pages && (!pages.cull.isValid() || pages.objects.size()!=geometry.meshletBuffer.getMeshletCount()))
                throw std::invalid_argument("Incompatible streamed draw table");
            if(pages.version!=geometry.streamed.version) {
                // Previous depth draws contain physical arena addresses.
                // A changed cut must bootstrap from today's commands.
                auto& bootstrap=m_sceneService.m_scene.visibility.bootstrap;
                bootstrap.invalidateAllRaw();
                bootstrap.invalidateAllSorted();
                m_sceneService.advanceShadowContentVersion();
            }
            geometry.streamed=pages;
            m_sceneService.refreshSceneView();
        }

		void initializeGltfUploadResult(const GltfModel& model, GltfUploadResult& outResult) const override
		{ m_sceneService.initializeGltfUploadResult(model, outResult); }

		void uploadGltfModelBatch(
			const GltfModel& model,
			std::span<const uint32_t> textureIndices,
			std::span<const uint32_t> materialIndices,
			std::span<const uint32_t> meshIndices,
			GltfUploadResult& ioResult,
			rhi::CommandBuffer& cmd) override
		{ m_sceneService.uploadGltfModelBatch(model, textureIndices, materialIndices, meshIndices, ioResult, cmd); }

		SceneUploadResult commitSceneUploadPlan(const SceneAsset& asset, const SceneUploadPlan& plan,
		                                        rhi::CommandBuffer& commands) override
		{ return m_sceneService.commitSceneUploadPlan(m_gi, asset, plan, commands); }

		void waitForRuntimeSceneReaders() override { m_sceneService.waitForRuntimeSceneReaders(); }

		const char* updateRuntimeScene(SceneAsset& asset, const SceneUploadResult& binding,
		                               RuntimeSceneUpdate changes) override
		{ return m_sceneService.applyRuntimeUpdate(m_gi, asset, binding, changes); }

		void executeUploadCommand(std::function<void(rhi::CommandBuffer&)> uploadFn) override
		{ m_sceneService.executeUploadCommand(std::move(uploadFn)); }

		void setSceneRenderingSuspended(bool suspended) override
		{
			m_sceneService.setSceneRenderingSuspended(suspended);
		}

		void destroyGltfResources(const GltfUploadResult& result) override
		{ m_sceneService.destroyGltfResources(result); }

		MaterialHandle getMaterialHandle(uint32_t slot) const override
		{ return m_sceneService.getMaterialHandle(slot); }

		void waitForIdle() override
		{ m_sceneService.waitForIdle(); }
	};

}
