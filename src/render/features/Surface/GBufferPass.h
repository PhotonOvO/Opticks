#pragma once

#include "../../graph/LocalPhase.h"
#include "../../draw/DrawStreamWriter.h"
#include <vector>
#ifdef DEMO_HAS_TVB2
#include "TVB2Surface.h"
#endif
#include "../../graph/PassBindings.h"

#include <cstdint>
#include <functional>
#include <memory>
#include <utility>

namespace demo
{
	struct MeshRecord;
    class GrassRaster;


	class GBufferPass : public LocalSurfacePhase
	{
	private:
		const VisibilityFrameData* m_visibility{};
	public:
		mutable uint32_t tvb2Triangles{};
        void setFrameInputs(const VisibilityFrameData* visibility) noexcept
		{
			m_visibility = visibility;
		}

	public:
		struct Bindings
		{
			bool localReadSupported{};
#ifdef HMOBILE_CINEMATIC
            rhi::Device* device{};
            std::function<std::array<rhi::TextureFormat,5>()> grassFormats;
#endif
#ifdef DEMO_HAS_TVB2
            std::function<bool(TVB2Target&, std::vector<TVB2Instance>&)> collectTVB2;
#endif
			GBufferPassView view{};
			std::function<void(uint32_t frameIndex, uint32_t objectCount)> publishRawCullingBootstrap{};
			std::function<void(bool usedRawCullingStream, uint32_t objectCount)> recordRawVisibilitySource{};
		};

		GBufferPass() = default;
		explicit GBufferPass(Bindings bindings);
		void setBindings(Bindings bindings) { m_bindings = std::move(bindings); }
		void setView(GBufferPassView view) { m_bindings.view = view; }

		[[nodiscard]] const char* getName() const override { return "GBufferPass"; }
		[[nodiscard]] bool staticDependencies() const noexcept override { return true; }
		[[nodiscard]] HandleSlice<PassResourceDependency> getDependencies() const override;
		[[nodiscard]] bool shouldRecord(const PassContext& context) const override;
		void execute(const PassContext& context) const override;
        void recordSurface(const PassContext&,const LocalReadPhase*) const override;

	private:
		// CPU scratch is reused between phases. Mesh records are borrowed only during replay.
		mutable DrawStreamWriter m_directStream;
		mutable std::vector<const MeshRecord*> m_directMeshes;
		Bindings m_bindings{};
#ifdef HMOBILE_CINEMATIC
        mutable std::vector<std::shared_ptr<GrassRaster>> m_grass;
#endif
#ifdef DEMO_HAS_TVB2
        mutable std::vector<std::unique_ptr<TVB2Surface>> m_tvbSlots;
        TVB2Surface* prepareTVB2(const PassContext&) const;
#endif
	};
} // namespace demo
