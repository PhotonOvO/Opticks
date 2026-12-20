#pragma once
#include "../frame/FrameOperations.h"
#include "../renderer/RendererCapabilities.h"

namespace demo
{
#if !defined(__ANDROID__)
	class SessionSceneValidation final : public ISceneValidation
	{
		SceneUpdates& m_sceneService;

	public:
		explicit SessionSceneValidation(SceneUpdates& scene) : m_sceneService(scene) {}

		void validateSceneRegistry() override
		{ m_sceneService.validateSceneRegistry(); }
	};
#endif
}
