#pragma once
#include "GPURuntime.h"
#include "../features/Presentation/Presentation.h"
#include <optional>

namespace demo
{
	// The presentation is engaged only by window initialization.
	struct DeviceSession final
	{
		GPURuntime gpu;
		std::optional<Presentation> display;
	};
}
