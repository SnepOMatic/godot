#!/usr/bin/env bash
# Generates the build-time sources uam's meson build would create (bison/flex
# parsers + mako-generated IR headers) into thirdparty/uam/generated/, so the
# SCons build (drivers/deko3d/SCsub) can compile uam for the Switch.
#
# Run once (and again after updating thirdparty/uam), on any Linux/WSL box or
# the devkitpro docker image:
#   apt-get install -y bison flex python3-mako      # (or: pip install mako)
#   drivers/deko3d/uam_generate.sh
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
SRC="$ROOT/thirdparty/uam/mesa-imported"
OUT="$ROOT/thirdparty/uam/generated"

for tool in bison flex python3; do
    command -v "$tool" >/dev/null || { echo "missing: $tool" >&2; exit 1; }
done
python3 -c "import mako" 2>/dev/null || { echo "missing python3 mako module (apt install python3-mako / pip install mako)" >&2; exit 1; }

mkdir -p "$OUT/glsl/glcpp"

# glsl/meson.build
bison -o "$OUT/glsl/glsl_parser.cpp" -p _mesa_glsl_ --defines="$OUT/glsl/glsl_parser.h" "$SRC/glsl/glsl_parser.yy"
flex -o "$OUT/glsl/glsl_lexer.cpp" "$SRC/glsl/glsl_lexer.ll"
python3 "$SRC/glsl/ir_expression_operation.py" enum     > "$OUT/glsl/ir_expression_operation.h"
python3 "$SRC/glsl/ir_expression_operation.py" constant > "$OUT/glsl/ir_expression_operation_constant.h"
python3 "$SRC/glsl/ir_expression_operation.py" strings  > "$OUT/glsl/ir_expression_operation_strings.h"

# glsl/glcpp/meson.build
bison -o "$OUT/glsl/glcpp/glcpp-parse.c" -p glcpp_parser_ --defines="$OUT/glsl/glcpp/glcpp-parse.h" "$SRC/glsl/glcpp/glcpp-parse.y"
flex -o "$OUT/glsl/glcpp/glcpp-lex.c" "$SRC/glsl/glcpp/glcpp-lex.l"

echo "uam sources generated in $OUT"
ls -la "$OUT/glsl" "$OUT/glsl/glcpp"
