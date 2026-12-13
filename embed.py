"""Turn the web page into a C++ array."""
import base64
import os
import sys


def page(path):
    """Read the page and insert its font."""
    with open(os.path.join(os.path.dirname(path), "pixel.woff"), "rb") as font:
        code = base64.b64encode(font.read())
    with open(path, "rb") as file:
        return file.read().replace(b"PIXEL_FONT", code)


if __name__ == "__main__":
    data = page(sys.argv[1])
    with open(sys.argv[2], "w") as out:
        out.write('#include "telemetry.h"\nconst char DASHBOARD[] = {%s};\n' % ",".join(str(b if b < 128 else b - 256) for b in data))
        out.write("const unsigned DASHBOARD_SIZE = sizeof DASHBOARD;\n")
