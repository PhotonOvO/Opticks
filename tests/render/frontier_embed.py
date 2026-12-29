"""Round trip shader libraries through the CMake binary embedding step."""
from pathlib import Path
import subprocess
import sys
import tempfile


def verify(cmake, source):
    name="frontier_test"
    script=Path(__file__).resolve().parents[2]/"cmake/EmbedBinary.cmake"
    with tempfile.TemporaryDirectory() as tmp:
        header=Path(tmp)/"shader.h"
        for n in (0,1,15,16,17,31,32,33,256,None):
            if n is None:
                path=Path(source).resolve(strict=True)
                data=path.read_bytes()
            else:
                data=bytes(range(n))
                path=Path(tmp)/"input"
                path.write_bytes(data)
            subprocess.run([cmake,"-DINPUT_FILE="+str(path),"-DOUTPUT_FILE="+str(header),
                            "-DVARIABLE_NAME="+name,"-P",str(script)],check=True)
            rows="".join("  "+"".join(f"0x{v:02x}u, " for v in data[i:i+16])+"\n"
                         for i in range(0,len(data),16))
            expected=("#pragma once\n\n#include <cstddef>\n#include <cstdint>\n\n"
                      f"inline constexpr uint8_t {name}[] = {{\n"+rows+"};\n"
                      f"inline constexpr size_t {name}_sizeInBytes = {len(data)}u;\n")
            if header.read_text()!=expected:
                raise ValueError(f"incorrect embedding for {path} ({n})")
    print("10 shader embedding tests passed")


if __name__=="__main__":
    verify(*sys.argv[1:])
