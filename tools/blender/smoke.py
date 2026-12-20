import sys
from pathlib import Path
import bpy

sys.path.insert(0, str(Path(__file__).parent))
import native_test

sun = bpy.data.objects['Light']
sun.data.type = 'SUN'
sun.data.energy = 4
native_test.run(sys.argv[-1], 'Cube', 3)
