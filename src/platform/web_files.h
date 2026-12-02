/**
 * @file    platform/web_files.h
 * @brief   Game files in a browser: a WASMFS backend reading them over HTTP.
 *
 * @license   BSD 3-Clause License
 *            See LICENSE file in the project root for full license text.
 */
#pragma once

#include <sys/types.h>

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <mutex>
#include <string>
#include <string_view>
#include <vector>

namespace bd::platform {

struct ManifestEntry {
  std::string path;
  uint64_t size = 0;
  std::string root;  // its blocks' root (platform/block_hashes.h) as 64 lower-case hex digits, or empty
};

// A manifest path: relative, '/'-separated, non-empty components other than "." and "..",
// printable ASCII without '\' or ':', at most 1024 bytes.
bool IsValidManifestPath(std::string_view path);

// One "<size> <path>" or "<size> sha256-64k:<root> <path>" per line, size in decimal bytes below 2^40
// and root 64 lower-case hex digits (blank lines skipped, CRLF accepted). Paths hold no ':', so a
// root is told from a path. False with error set on the first invalid line, a path listed twice, more than 65536
// entries or more than 4 MiB of text.
bool ParseManifest(std::string_view text, std::vector<ManifestEntry>& entries, std::string& error);

// The path with every byte outside RFC 3986's unreserved set and '/' percent-encoded, for a URL.
std::string EncodeUrlPath(std::string_view path);

// The URL of a game file: base_url, the encoded path ("/dir/name"), and "?v=<root>" when the
// manifest gave its root. A versioned URL names content that never changes, so the browser can keep
// it without asking again, and a deployment that changes the file changes the URL.
std::string GameFileUrl(std::string_view base_url, std::string_view path, std::string_view root);

// The URL of a run of count blocks from block first of a hashed file (platform/block_fetch.h): its
// versioned URL (GameFileUrl with a root) and "&b=<first>&n=<count>".
std::string BlockRunUrl(std::string_view versioned_url, uint64_t first, uint64_t count);

// The URL of a game file's block list (platform/block_hashes.h): "?blocks=<root>" in place of "?v=".
std::string BlockListUrl(std::string_view base_url, std::string_view path, std::string_view root);

// The value of a header in a block of "Name: value" lines (CRLF or LF), the name matched without
// regard to case, or an empty view.
std::string_view FindHeader(std::string_view headers, std::string_view name);

// "bytes FIRST-LAST/TOTAL", TOTAL being "*" (0 here) when unknown. False for anything else, a
// range that ends before it starts, or numbers that don't fit.
bool ParseContentRange(std::string_view value, uint64_t& first, uint64_t& last, uint64_t& total);

// What to do with a response: use it, ask again (a network error, 408, 429, 5xx), or give up.
enum class FetchVerdict { kOk, kRetry, kFail };

struct FetchCheck {
  FetchVerdict verdict = FetchVerdict::kFail;
  const char* reason = "";
};

// Responses at most this big may come whole (200) for a ranged request: a server that ignores Range
// on anything larger is refused rather than loaded into the heap.
inline constexpr uint64_t kWholeBodyLimitBytes = 1u << 20;

// A ranged GET of [offset, offset + length) of a file of file_size bytes (0 when not known): a 206
// whose Content-Range is exactly that range, with exactly length bytes and the file's size if it
// gives one, or a 200 of a whole file of at most kWholeBodyLimitBytes that holds the range.
FetchCheck CheckRangeResponse(unsigned status, std::string_view content_range, uint64_t offset, uint64_t length,
                              uint64_t received, uint64_t file_size);

// A whole GET (the manifest): a 200 of at most max_bytes.
FetchCheck CheckWholeResponse(unsigned status, uint64_t received, uint64_t max_bytes);

// Milliseconds to wait before attempt `attempt` (1, 2, ...) of a request: doubling from 250, at
// most 4000.
uint32_t RetryDelayMs(unsigned attempt);

// How long a request that keeps failing for a reason worth retrying (no network, a timeout, a busy
// server) is retried before the game's read fails: long enough to ride out a dropped connection or
// a laptop waking, rather than the game seeing a read error after a few seconds.
constexpr uint64_t kRetryBudgetMs = 5 * 60 * 1000;

// Whether to try a request again after attempt `attempt` failed, elapsed_ms after its first try:
// at least 4 attempts, then as long as the next one would start within kRetryBudgetMs.
bool KeepRetrying(unsigned attempt, uint64_t elapsed_ms);

// The read-ahead window of a stream (a movie, streamed music: read front to back, too large to
// keep). Reads are served from the block being read; the next block is asked for (queue) as soon
// as one is read from, and fetched elsewhere (RunPrefetch), so a reader keeping pace with playback
// never waits on the network. A read elsewhere (a seek), or one whose read-ahead failed, fetches
// its block itself. Only two blocks are held. Thread-safe; the browser build runs the fetches on
// one prefetch thread (web_files.cpp).
class StreamWindow {
 public:
  // Fills out with bytes [offset, offset + length) of the stream, false on failure.
  using FetchRangeFn = std::function<bool(uint64_t offset, size_t length, uint8_t* out)>;
  // Asks for RunPrefetch(index) to be called, on another thread or later.
  using QueuePrefetchFn = std::function<void(uint64_t index)>;

  StreamWindow(uint64_t size, size_t block_bytes, FetchRangeFn fetch, QueuePrefetchFn queue,
               std::atomic<uint64_t>* wait_us = nullptr);

  // Up to len bytes from offset into buf: the count, 0 at or past the end, -EIO if nothing could be
  // fetched. wait_us, if given, gains the time spent waiting for blocks.
  ssize_t Read(uint8_t* buf, size_t len, uint64_t offset);

  // Fetches block index for the read-ahead (a queued request).
  void RunPrefetch(uint64_t index);

  uint64_t size() const { return size_; }

 private:
  struct Block {
    uint64_t index = UINT64_MAX;
    std::vector<uint8_t> data;
  };

  uint64_t BlockCount() const;
  size_t BlockLength(uint64_t index) const;
  bool FetchBlock(uint64_t index, std::vector<uint8_t>& data) const;

  const uint64_t size_;
  const size_t block_bytes_;
  FetchRangeFn fetch_;
  QueuePrefetchFn queue_;
  std::atomic<uint64_t>* wait_us_;
  std::mutex mutex_;
  std::condition_variable ready_;
  Block current_;
  Block next_;  // next_.index set while its fetch is asked for, in flight or done
  bool next_pending_ = false;
  bool next_failed_ = false;
};

#if defined(__EMSCRIPTEN__)
// Mounts base_url's files, as base_url/manifest.txt lists them, at mount_point. Sizes come from the
// manifest; a read is made by synchronous requests on the calling thread (1 MiB block URLs for a
// file with a root in the manifest, a range request otherwise), which must not be the page's main
// thread (synchronous requests are allowed on workers only). Files under stream_prefixes
// ("movie/") are streams: read ahead a block at a time in the background, and never kept.
bool MountGameFiles(const char* mount_point, const char* base_url, std::vector<std::string> stream_prefixes);

// Prints the requests made and bytes received so far.
void ReportGameFileTraffic();
#endif

}  // namespace bd::platform
