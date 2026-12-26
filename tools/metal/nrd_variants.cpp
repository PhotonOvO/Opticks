// Ask the SDK which permutations the diffuse + specular REBLUR instance needs.
#include <NRD.h>
#include <cstdio>

int main()
{
    nrd::Instance* instance{};
    const nrd::DenoiserDesc denoiser{1, nrd::Denoiser::REBLUR_DIFFUSE_SPECULAR};
    if (nrd::CreateInstance({{}, &denoiser, 1}, instance) != nrd::Result::SUCCESS) return 1;
    const auto& desc = *nrd::GetInstanceDesc(*instance);
    for (unsigned i = 0; i < desc.pipelinesNum; ++i)
        std::puts(desc.pipelines[i].shaderIdentifier);
    nrd::DestroyInstance(*instance);
}
