/**
 * @file    gpu/constant_reads.h
 * @brief   How much of its float constant block a WebGPU shader module reads.
 *
 * @license   BSD 3-Clause License
 *            See LICENSE file in the project root for full license text.
 *
 * Kept free of the device and the SDK so it can be tested on its own
 * (tests/reblue-web in the re:Blue Web repository).
 */
#pragma once

#include <cstdint>
#include <string_view>

namespace bd::gpu {

// A guest constant block: 256 registers of 16 bytes.
inline constexpr std::uint32_t kConstantRegisterBytes = 16;
inline constexpr std::uint32_t kWholeConstantBlock = 256 * kConstantRegisterBytes;

// The bytes from the start of its constant block that a module reads: the size of its struct
// `name` (typeVertexShaderConstants or typePixelShaderConstants), as XenosRecomp and naga write it.
// The struct ends at the last register the shader reads (gaps before it are padding members), and
// WebGPU clamps an array index to its array, so no read reaches past it.
//
// 0 when the module has no such struct (it reads none of the block). kWholeConstantBlock when the
// struct isn't what's expected: a member other than vec4<f32> or array<vec4<f32>, N>, an attribute,
// no closing brace, or more than a block.
//
// Uploading only these bytes is about a third of the 4 KiB a block was: the browser copies each
// upload into the GPU process, and the blocks were 7 MiB a frame (Firefox, 2026-12-05).
constexpr std::uint32_t ConstantBytesRead(std::string_view wgsl, std::string_view name) {
  // "struct NAME {" exactly, so a longer name that starts the same isn't taken for it.
  std::size_t at = std::string_view::npos;
  for (std::size_t from = 0;;) {
    const std::size_t found = wgsl.find("struct ", from);
    if (found == std::string_view::npos)
      return 0;
    const std::size_t after = found + 7;
    if (wgsl.substr(after, name.size()) == name && wgsl.substr(after + name.size(), 2) == " {") {
      at = after + name.size() + 2;
      break;
    }
    from = after;
  }
  const std::size_t end = wgsl.find("\n}", at);
  if (end == std::string_view::npos)
    return kWholeConstantBlock;

  const auto trim = [](std::string_view s) {
    while (!s.empty() && (s.front() == ' ' || s.front() == '\t' || s.front() == '\r'))
      s.remove_prefix(1);
    while (!s.empty() && (s.back() == ' ' || s.back() == '\t' || s.back() == '\r'))
      s.remove_suffix(1);
    return s;
  };
  constexpr std::string_view kVec4 = "vec4<f32>";
  constexpr std::string_view kArray = "array<vec4<f32>, ";

  std::uint32_t registers = 0;
  std::string_view body = wgsl.substr(at, end - at);
  while (!body.empty()) {
    const std::size_t line_end = body.find('\n');
    std::string_view line = trim(body.substr(0, line_end));
    body = line_end == std::string_view::npos ? std::string_view{} : body.substr(line_end + 1);
    if (line.empty())
      continue;
    if (line.front() == '@')
      return kWholeConstantBlock;
    const std::size_t colon = line.find(':');
    if (colon == std::string_view::npos)
      return kWholeConstantBlock;
    std::string_view type = trim(line.substr(colon + 1));
    if (!type.empty() && type.back() == ',')
      type.remove_suffix(1);
    type = trim(type);
    std::uint32_t count = 0;
    if (type == kVec4) {
      count = 1;
    } else if (type.substr(0, kArray.size()) == kArray && type.size() > kArray.size() + 1 &&
               type.back() == '>') {
      const std::string_view digits = type.substr(kArray.size(), type.size() - kArray.size() - 1);
      if (digits.size() > 3)
        return kWholeConstantBlock;
      for (const char c : digits) {
        if (c < '0' || c > '9')
          return kWholeConstantBlock;
        count = count * 10 + std::uint32_t(c - '0');
      }
      if (count == 0)
        return kWholeConstantBlock;
    } else {
      return kWholeConstantBlock;
    }
    registers += count;
    if (registers * kConstantRegisterBytes > kWholeConstantBlock)
      return kWholeConstantBlock;
  }
  return registers * kConstantRegisterBytes;
}

}  // namespace bd::gpu
