"""Turn a file into a C++ array."""
import sys

data = open(sys.argv[1], "rb").read()
with open(sys.argv[2], "w") as out:
    out.write('#include "telemetry.h"\nconst char DASHBOARD[] = {%s};\n' % ",".join(str(b if b < 128 else b - 256) for b in data))
    out.write("const unsigned DASHBOARD_SIZE = sizeof DASHBOARD;\n")
