"""Build the NRD compute permutations selected by the native SDK."""
from pathlib import Path
import json
import re
import subprocess
import sys


def compile_variants(tool, compiler, converter, shaders, math, config, output):
    identifiers = subprocess.check_output([tool], text=True).splitlines()
    entries = []
    header = ['#pragma once', '#include <string_view>', 'namespace demo::frontier {',
              'struct NrdKernel { std::string_view name; std::span<const std::byte> data; rhi::Extent3D group; };']
    for i, identifier in enumerate(sorted(set(identifiers))):
        source, *defines = identifier.split('|')
        name = f'nrdKernel{i}'
        dxil = output.parent / (name + '.dxil')
        lib = dxil.with_suffix('.metallib')
        subprocess.run([compiler, '-T', 'cs_6_6', '-E', 'main', '-DNRD_INTERNAL',
                        '-I', math, '-I', config, *('-D' + flag for flag in defines),
                        Path(shaders) / source, '-Fo', dxil], check=True)
        listing = subprocess.check_output([compiler, '-dumpbin', dxil], text=True)
        group = re.search(r'NumThreads=\((\d+,\s*\d+,\s*\d+)\)', listing)
        if not group:
            raise RuntimeError(f'No thread group size for {identifier}')
        # NRD uses register space 1 for its constants and two samplers.
        subprocess.run([converter, dxil, 'main', lib, '32', '32', '2', 'macosx', '1'], check=True)
        data = lib.read_bytes()
        header.append(f'inline constexpr unsigned char {name}[] = {{')
        for off in range(0, len(data), 32):
            header.append(','.join(map(str, data[off:off + 32])) + ',')
        header.append('};')
        entries.append('{' + json.dumps(identifier) + ',std::as_bytes(std::span{' +
                       name + '}),{' + group[1] + '}},')
    output.write_text('\n'.join(header + ['inline const NrdKernel nrdKernels[] = {'] + entries + ['};', '}\n']))


if __name__ == '__main__':
    compile_variants(*sys.argv[1:-1], Path(sys.argv[-1]))
