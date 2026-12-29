#pragma once
#include "RendererFactory.h"
#include <stdexcept>
#include <vector>

namespace demo
{
	// One render thread. Select between frames. Each slot keeps its services,
	// GPU scene, output and temporal history alive across switches.
	class RendererManager final
	{
		std::vector<std::unique_ptr<RendererCreateResult>> products;
		size_t selected{};

	public:
		RendererManager() = default;
		RendererManager(const RendererManager&) = delete;
		RendererManager& operator=(const RendererManager&) = delete;

		~RendererManager()
		{
			for (auto& product : products)
				if (product->renderer->support().initialized)
					product->renderer->shutdown();
		}

		size_t addHeadless(RendererType type, rhi::BackendType backend, ScreenFeatures features,
		                   rhi::Extent2D extent, rhi::TextureFormat format)
		{
			return add(type, backend, features, [&](IRenderer& renderer) {
				return renderer.initializeHeadless(extent, format);
			});
		}

		size_t addWindow(RendererType type, rhi::BackendType backend, ScreenFeatures features,
		                 void* window, rhi::Surface& surface, bool sync)
		{
			return add(type, backend, features, [&](IRenderer& renderer) {
				return renderer.initialize(window, surface, sync);
			});
		}

		[[nodiscard]] size_t size() const noexcept { return products.size(); }
		[[nodiscard]] const RendererCreateResult& active() const { return *products.at(selected); }

		const RendererCreateResult& select(size_t slot)
		{
			const auto& product = *products.at(slot);
			selected = slot;
			return product;
		}

	private:
		template<class Initialize>
		size_t add(RendererType type, rhi::BackendType backend, ScreenFeatures features, Initialize initialize)
		{
			auto product = std::unique_ptr<RendererCreateResult>(
				new RendererCreateResult(RendererFactory::create(type, backend, features)));
			if (!*product) throw std::runtime_error(product->diagnostic);
			products.reserve(products.size() + 1);
			if (!initialize(*product->renderer))
				throw std::runtime_error("Renderer initialization failed");
			products.push_back(std::move(product));
			return products.size() - 1;
		}
	};
}
