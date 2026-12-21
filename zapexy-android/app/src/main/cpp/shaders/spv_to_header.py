#!/usr/bin/env python3
"""Convert a compiled SPIR-V binary into a C++20 constexpr uint32_t header."""
import pathlib
import struct
import sys


def main() -> int:
    if len(sys.argv) != 4:
        print(f"Usage: {sys.argv[0]} <input.spv> <output.h> <symbol_name>", file=sys.stderr)
        return 2

    spv_path = pathlib.Path(sys.argv[1])
    out_path = pathlib.Path(sys.argv[2])
    symbol = sys.argv[3]

    data = spv_path.read_bytes()
    if len(data) == 0 or len(data) % 4 != 0:
        print(f"Invalid SPIR-V size ({len(data)} bytes) in {spv_path}", file=sys.stderr)
        return 1

    words = struct.unpack(f"<{len(data) // 4}I", data)
    out_path.parent.mkdir(parents=True, exist_ok=True)

    lines = [
        "#pragma once",
        "#include <array>",
        "#include <cstdint>",
        "",
        f"namespace zapexy::shaders {{",
        f"inline constexpr std::array<uint32_t, {len(words)}> {symbol} = {{",
    ]
    for i in range(0, len(words), 8):
        chunk = ", ".join(f"0x{w:08x}u" for w in words[i : i + 8])
        lines.append(f"    {chunk},")
    lines.append("};")
    lines.append("} // namespace zapexy::shaders")
    lines.append("")

    out_path.write_text("\n".join(lines), encoding="utf-8")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
