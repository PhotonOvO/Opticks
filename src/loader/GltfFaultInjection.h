#pragma once

#include <cstdint>

namespace demo::gltf {

enum class GltfFaultPoint : uint8_t
{
	parse,
	postParseValidation,
	allocation,
	count
};


class GltfFaultInjector
{
public:
	virtual ~GltfFaultInjector() = default;

	[[nodiscard]] virtual bool shouldFail(GltfFaultPoint point) noexcept = 0;
};

class NoGltfFaultInjector final : public GltfFaultInjector
{
public:
	[[nodiscard]] bool shouldFail(GltfFaultPoint point) noexcept override { return false; }
};

} // namespace demo::gltf
