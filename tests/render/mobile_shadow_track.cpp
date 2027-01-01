#include "../../src/render/features/Shadow/CSMTrackFit.h"

int main()
{
	using demo::fitShadowTrack;
	const glm::mat4 identity(1.f);
	std::array<glm::mat4, 2> poses{identity, identity};
	poses[0][3].x = -3.f;
	poses[1][3].x = 5.f;
	std::array<glm::vec3, 8> corners{};
	for (int i = 0; i < 8; ++i)
		corners[i] = glm::vec3(i & 1 ? -1.f : 1.f, i & 2 ? 2.f : -2.f, i & 4 ? -1.f : -3.f);

	const auto exact = fitShadowTrack(poses, corners, identity, 5.f, .125f);
	if (!exact || *exact != glm::vec2(1.f, 0.f)) return 1;
	if (fitShadowTrack({}, corners, identity, 5.f, .125f)) return 2;
	if (fitShadowTrack(poses, corners, identity, 4.99f, .125f)) return 3;
	glm::mat4 rotated(1.f);
	rotated[0] = glm::vec4(0, 1, 0, 0);
	rotated[1] = glm::vec4(-1, 0, 0, 0);
	const auto vertical = fitShadowTrack(poses, corners, rotated, 5.f, .125f);
	if (!vertical || *vertical != glm::vec2(0.f, 1.f)) return 4;

	// The continuous fit is exact, but neither adjacent texel covers the track.
	for (auto& pose : poses) pose[3].x += .0625f;
	if (fitShadowTrack(poses, corners, identity, 5.f, .125f)) return 5;
	if (!fitShadowTrack(poses, corners, identity, 5.0625f, .125f)) return 6;
	poses[0][3].y = std::numeric_limits<float>::quiet_NaN();
	if (fitShadowTrack(poses, corners, identity, 6.f, .125f)) return 7;
	return 0;
}
