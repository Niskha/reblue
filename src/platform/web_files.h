/**
 * @file    platform/web_files.h
 * @brief   Game files in a browser: a WASMFS backend reading them over HTTP.
 *
 * @license   BSD 3-Clause License
 *            See LICENSE file in the project root for full license text.
 */
#pragma once

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace bd::platform {

struct ManifestEntry {
  std::string path;
  uint64_t size = 0;
};

// A manifest path: relative, '/'-separated, non-empty components other than "." and "..",
// printable ASCII without '\' or ':', at most 1024 bytes.
bool IsValidManifestPath(std::string_view path);

// One "<size> <path>" per line, size in decimal bytes below 2^40 (blank lines skipped, CRLF
// accepted). False with error set on the first invalid line, a path listed twice, more than 65536
// entries or more than 4 MiB of text.
bool ParseManifest(std::string_view text, std::vector<ManifestEntry>& entries, std::string& error);

// The path with every byte outside RFC 3986's unreserved set and '/' percent-encoded, for a URL.
std::string EncodeUrlPath(std::string_view path);

#if defined(__EMSCRIPTEN__)
// Mounts base_url's files, as base_url/manifest.txt lists them, at mount_point. Sizes come from the
// manifest; a read is an HTTP range request made on the calling thread, which must not be the page's
// main thread (synchronous requests are allowed on workers only). Files under stream_prefixes
// ("movie/") are streams: read ahead a block at a time in the background, and never kept.
bool MountGameFiles(const char* mount_point, const char* base_url, std::vector<std::string> stream_prefixes);

// Prints the requests made and bytes received so far.
void ReportGameFileTraffic();
#endif

}  // namespace bd::platform
