#!/usr/bin/env python3
"""Checks that a WGSL host shader keeps dxc's constant layout (run by cmake/wgsl.cmake).

Usage: spirv_uniform_layouts.py DXC_SPIRV ROUND_TRIP_SPIRV

naga 22 writes WGSL structs without SPIR-V's member offsets, so a gap the HLSL didn't pad would
silently move every constant after it. The WGSL is converted back to SPIR-V with naga, and each
uniform block's member offsets (by descriptor set and binding) must equal those in dxc's SPIR-V.
A block that is a single struct at offset 0 (how naga wraps a WGSL uniform struct) is unwrapped.
XenosRecomp makes the same check for the game's shaders (uniformLayouts in its main.cpp)."""
import struct
import sys


def uniform_layouts(data: bytes):
    if len(data) % 4 or len(data) < 20:
        raise ValueError("not a SPIR-V module")
    words = struct.unpack(f"<{len(data) // 4}I", data)
    if words[0] != 0x07230203:
        raise ValueError("not a SPIR-V module (magic)")
    sets, bindings, pointees, variables, offsets, members = {}, {}, {}, {}, {}, {}
    at = 5
    while at < len(words):
        opcode, count = words[at] & 0xFFFF, words[at] >> 16
        if count == 0 or at + count > len(words):
            raise ValueError("malformed instruction")
        op = words[at:at + count]
        if opcode == 71 and count >= 4 and op[2] == 34:
            sets[op[1]] = op[3]
        elif opcode == 71 and count >= 4 and op[2] == 33:
            bindings[op[1]] = op[3]
        elif opcode == 72 and count >= 5 and op[3] == 35:
            offsets.setdefault(op[1], {})[op[2]] = op[4]
        elif opcode == 30:
            members[op[1]] = list(op[2:])
        elif opcode == 32 and count >= 4 and op[2] == 2:
            pointees[op[1]] = op[3]
        elif opcode == 59 and count >= 4 and op[3] == 2:
            variables[op[2]] = op[1]
        at += count
    layouts = {}
    for variable, pointer in variables.items():
        if pointer not in pointees or variable not in sets or variable not in bindings:
            continue
        kind = pointees[pointer]
        own = offsets.get(kind, {})
        if len(own) == 1 and own.get(0) == 0 and len(members.get(kind, [])) == 1 and members[kind][0] in offsets:
            kind = members[kind][0]
        layouts[(sets[variable], bindings[variable])] = [offsets[kind][m] for m in sorted(offsets.get(kind, {}))]
    return layouts


def main() -> int:
    if len(sys.argv) != 3:
        print(__doc__.splitlines()[2], file=sys.stderr)
        return 2
    with open(sys.argv[1], "rb") as f:
        expected = uniform_layouts(f.read())
    with open(sys.argv[2], "rb") as f:
        actual = uniform_layouts(f.read())
    for key, layout in sorted(expected.items()):
        if actual.get(key) != layout:
            print(f"{sys.argv[1]}: uniform block set {key[0]} binding {key[1]} has other member offsets in WGSL: "
                  f"{actual.get(key)} instead of {layout}", file=sys.stderr)
            return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
