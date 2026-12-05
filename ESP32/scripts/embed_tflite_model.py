Import("env")

from pathlib import Path


project_dir = Path(env.subst("$PROJECT_DIR"))
model_path = project_dir / "models" / "node1_cam" / "chili_disease_mobilenet_quant.tflite"
if not model_path.is_file():
    raise RuntimeError("TFLite model not found: {}".format(model_path))

model = model_path.read_bytes()
generated_dir = Path(env.subst("$BUILD_DIR")) / "generated_model"
generated_dir.mkdir(parents=True, exist_ok=True)
header_path = generated_dir / "model_data.h"

with header_path.open("w", encoding="ascii", newline="\n") as header:
    header.write("#pragma once\n#include <cstddef>\n\n")
    header.write("alignas(16) const unsigned char chili_disease_model[] = {\n")
    for offset in range(0, len(model), 16):
        row = model[offset:offset + 16]
        header.write("  " + ", ".join("0x{:02x}".format(byte) for byte in row) + ",\n")
    header.write("};\n")
    header.write("constexpr size_t chili_disease_model_size = sizeof(chili_disease_model);\n")

env.Append(CPPPATH=[str(generated_dir)])
