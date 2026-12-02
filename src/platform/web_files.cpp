/**
 * @file    platform/web_files.cpp
 * @brief   Game files in a browser: a WASMFS backend mounted at a directory that reads each file on
 *          demand over HTTP.
 *
 * @license   BSD 3-Clause License
 *            See LICENSE file in the project root for full license text.
 */
//
// Emscripten's own fetch backend learns a file's size from the network, and the SDK stats every
// file under the game folder when it mounts it, so that backend downloaded most of the disc before
// the game read anything. Here sizes come from a manifest served beside the files (manifest.txt:
// "<size> [sha256-64k:<root>] <path>" per line), and a read is made by synchronous requests on the
// calling thread: game threads are workers, where synchronous requests are allowed, so nothing
// waits on the page's main thread and no proxy thread is needed. When the manifest gives a file's
// root, the file is read as fixed 1 MiB block URLs (<path>?v=<root>&b=<n>, cached by the browser as
// immutable; runs of up to 8, platform/block_fetch.h, decision 0014), each checked against the
// file's block list of 64 KiB hashes (platform/block_hashes.h). A file without a root is read by
// unchecked range requests, so a deployment's manifest should give every file one. The manifest and every response are untrusted: paths are validated,
// URLs percent-encoded, and a response must hold exactly the bytes asked for.
#include "platform/web_files.h"

#include <algorithm>
#include <cerrno>
#include <charconv>
#include <chrono>
#include <cstring>
#include <unordered_set>

#if defined(__EMSCRIPTEN__)
#include <emscripten/em_js.h>
#include <emscripten/fetch.h>
#include <emscripten/proxying.h>
#include <emscripten/threading.h>
#include <emscripten/wasmfs.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <emscripten/emscripten.h>

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <deque>
#include <memory>
#include <mutex>
#include <thread>
#include <unordered_map>

#include "platform/block_fetch.h"
#include "platform/block_hashes.h"

// WASMFS's backend interface (system/lib/wasmfs), pinned with the Emscripten version.
#include "backend.h"
#include "memory_backend.h"
#include "wasmfs.h"
#endif

namespace bd::platform {

namespace {

constexpr size_t kMaxManifestBytes = 4u << 20;
constexpr size_t kMaxPathBytes = 1024;
constexpr size_t kMaxFiles = 65536;
constexpr std::string_view kRootPrefix = "sha256-64k:";
constexpr size_t kRootHexDigits = 64;
constexpr uint64_t kMaxFileBytes = uint64_t{1} << 40;

bool IsLowerHex(std::string_view text) {
  for (char c : text) {
    if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'))) {
      return false;
    }
  }
  return true;
}

bool ValidComponent(std::string_view component) {
  if (component.empty() || component == "." || component == "..") {
    return false;
  }
  for (char c : component) {
    if (c < 0x20 || c > 0x7e || c == '\\' || c == ':') {
      return false;
    }
  }
  return true;
}

}  // namespace

bool IsValidManifestPath(std::string_view path) {
  if (path.empty() || path.size() > kMaxPathBytes || path.front() == '/') {
    return false;
  }
  size_t start = 0;
  while (true) {
    const size_t end = path.find('/', start);
    const size_t stop = (end == std::string_view::npos) ? path.size() : end;
    if (!ValidComponent(path.substr(start, stop - start))) {
      return false;
    }
    if (end == std::string_view::npos) {
      return true;
    }
    start = end + 1;
  }
}

bool ParseManifest(std::string_view text, std::vector<ManifestEntry>& entries, std::string& error) {
  entries.clear();
  if (text.size() > kMaxManifestBytes) {
    error = "manifest too large";
    return false;
  }
  std::unordered_set<std::string_view> seen;
  size_t line_number = 0;
  size_t start = 0;
  while (start < text.size()) {
    size_t end = text.find('\n', start);
    if (end == std::string_view::npos) {
      end = text.size();
    }
    std::string_view line = text.substr(start, end - start);
    start = end + 1;
    ++line_number;
    if (!line.empty() && line.back() == '\r') {
      line.remove_suffix(1);
    }
    if (line.empty()) {
      continue;
    }
    const std::string where = " on line " + std::to_string(line_number);
    const size_t space = line.find(' ');
    if (space == std::string_view::npos || space == 0) {
      error = "expected \"<size> [sha256-64k:<root>] <path>\"" + where;
      return false;
    }
    uint64_t size = 0;
    const char* first = line.data();
    const char* last = line.data() + space;
    const auto [ptr, ec] = std::from_chars(first, last, size);
    if (ec != std::errc() || ptr != last || size >= kMaxFileBytes) {
      error = "invalid size" + where;
      return false;
    }
    std::string_view path = line.substr(space + 1);
    std::string_view root;
    if (path.substr(0, kRootPrefix.size()) == kRootPrefix) {
      const size_t root_end = path.find(' ');
      if (root_end != std::string_view::npos) {
        root = path.substr(kRootPrefix.size(), root_end - kRootPrefix.size());
      }
      if (root.size() != kRootHexDigits || !IsLowerHex(root)) {
        error = "invalid root" + where;
        return false;
      }
      path = path.substr(root_end + 1);
    }
    if (!IsValidManifestPath(path)) {
      error = "invalid path" + where;
      return false;
    }
    if (!seen.insert(path).second) {
      error = "path listed twice" + where;
      return false;
    }
    if (entries.size() == kMaxFiles) {
      error = "too many files";
      return false;
    }
    entries.push_back({std::string(path), size, std::string(root)});
  }
  return true;
}

std::string EncodeUrlPath(std::string_view path) {
  static constexpr char kHex[] = "0123456789ABCDEF";
  std::string out;
  out.reserve(path.size());
  for (unsigned char c : path) {
    const bool unreserved = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') ||
                            c == '-' || c == '.' || c == '_' || c == '~' || c == '/';
    if (unreserved) {
      out += static_cast<char>(c);
    } else {
      out += '%';
      out += kHex[c >> 4];
      out += kHex[c & 15];
    }
  }
  return out;
}

std::string GameFileUrl(std::string_view base_url, std::string_view path, std::string_view root) {
  std::string url(base_url);
  url += EncodeUrlPath(path);
  if (!root.empty()) {
    url += "?v=";
    url += root;
  }
  return url;
}

std::string BlockRunUrl(std::string_view versioned_url, uint64_t first, uint64_t count) {
  std::string url(versioned_url);
  url += "&b=";
  url += std::to_string(first);
  url += "&n=";
  url += std::to_string(count);
  return url;
}

std::string BlockListUrl(std::string_view base_url, std::string_view path, std::string_view root) {
  std::string url(base_url);
  url += EncodeUrlPath(path);
  url += "?blocks=";
  url += root;
  return url;
}

namespace {

bool IsRetryableStatus(unsigned status) {
  // 0: the request never completed (network error, timeout, aborted).
  return status == 0 || status == 408 || status == 429 || (status >= 500 && status <= 599);
}

bool ParseUnsigned(std::string_view text, uint64_t& value) {
  if (text.empty()) {
    return false;
  }
  const auto [ptr, ec] = std::from_chars(text.data(), text.data() + text.size(), value);
  return ec == std::errc() && ptr == text.data() + text.size();
}

char Lower(char c) { return (c >= 'A' && c <= 'Z') ? static_cast<char>(c - 'A' + 'a') : c; }

}  // namespace

std::string_view FindHeader(std::string_view headers, std::string_view name) {
  size_t start = 0;
  while (start < headers.size()) {
    size_t end = headers.find('\n', start);
    if (end == std::string_view::npos) {
      end = headers.size();
    }
    std::string_view line = headers.substr(start, end - start);
    start = end + 1;
    if (!line.empty() && line.back() == '\r') {
      line.remove_suffix(1);
    }
    const size_t colon = line.find(':');
    if (colon != name.size()) {
      continue;
    }
    bool same = true;
    for (size_t i = 0; i < name.size() && same; ++i) {
      same = Lower(line[i]) == Lower(name[i]);
    }
    if (!same) {
      continue;
    }
    std::string_view value = line.substr(colon + 1);
    while (!value.empty() && (value.front() == ' ' || value.front() == '\t')) {
      value.remove_prefix(1);
    }
    while (!value.empty() && (value.back() == ' ' || value.back() == '\t')) {
      value.remove_suffix(1);
    }
    return value;
  }
  return {};
}

bool ParseContentRange(std::string_view value, uint64_t& first, uint64_t& last, uint64_t& total) {
  constexpr std::string_view kUnit = "bytes ";
  if (value.substr(0, kUnit.size()) != kUnit) {
    return false;
  }
  value.remove_prefix(kUnit.size());
  const size_t dash = value.find('-');
  const size_t slash = value.find('/');
  if (dash == std::string_view::npos || slash == std::string_view::npos || dash > slash) {
    return false;
  }
  if (!ParseUnsigned(value.substr(0, dash), first) || !ParseUnsigned(value.substr(dash + 1, slash - dash - 1), last) ||
      last < first) {
    return false;
  }
  const std::string_view size = value.substr(slash + 1);
  if (size == "*") {
    total = 0;
    return true;
  }
  return ParseUnsigned(size, total) && last < total;
}

FetchCheck CheckRangeResponse(unsigned status, std::string_view content_range, uint64_t offset, uint64_t length,
                              uint64_t received, uint64_t file_size) {
  if (IsRetryableStatus(status)) {
    return {FetchVerdict::kRetry, "network error or server busy"};
  }
  if (length == 0) {
    return {FetchVerdict::kFail, "empty range"};
  }
  if (status == 206) {
    uint64_t first = 0, last = 0, total = 0;
    if (!ParseContentRange(content_range, first, last, total)) {
      return {FetchVerdict::kFail, "206 without a valid Content-Range"};
    }
    if (first != offset || last != offset + length - 1) {
      return {FetchVerdict::kFail, "Content-Range is not the range asked for"};
    }
    if (total != 0 && file_size != 0 && total != file_size) {
      return {FetchVerdict::kFail, "Content-Range size differs from the manifest's"};
    }
    if (received != length) {
      return {FetchVerdict::kFail, "body length differs from the range"};
    }
    return {FetchVerdict::kOk, ""};
  }
  if (status == 200) {
    if (file_size == 0 || file_size > kWholeBodyLimitBytes) {
      return {FetchVerdict::kFail, "server ignored the Range header"};
    }
    if (received != file_size || offset + length > received) {
      return {FetchVerdict::kFail, "whole body differs from the manifest's size"};
    }
    return {FetchVerdict::kOk, ""};
  }
  return {FetchVerdict::kFail, "unexpected status"};
}

FetchCheck CheckWholeResponse(unsigned status, uint64_t received, uint64_t max_bytes) {
  if (IsRetryableStatus(status)) {
    return {FetchVerdict::kRetry, "network error or server busy"};
  }
  if (status != 200) {
    return {FetchVerdict::kFail, "unexpected status"};
  }
  if (received > max_bytes) {
    return {FetchVerdict::kFail, "body too large"};
  }
  return {FetchVerdict::kOk, ""};
}

uint32_t RetryDelayMs(unsigned attempt) {
  if (attempt <= 1) {
    return 250;
  }
  const unsigned shift = std::min(attempt - 1, 4u);
  return std::min<uint32_t>(250u << shift, 4000u);
}

bool KeepRetrying(unsigned attempt, uint64_t elapsed_ms) {
  return attempt < 4 || elapsed_ms + RetryDelayMs(attempt) < kRetryBudgetMs;
}

StreamWindow::StreamWindow(uint64_t size, size_t block_bytes, FetchRangeFn fetch, QueuePrefetchFn queue,
                           std::atomic<uint64_t>* wait_us)
    : size_(size), block_bytes_(block_bytes), fetch_(std::move(fetch)), queue_(std::move(queue)), wait_us_(wait_us) {}

uint64_t StreamWindow::BlockCount() const { return (size_ + block_bytes_ - 1) / block_bytes_; }

size_t StreamWindow::BlockLength(uint64_t index) const {
  return static_cast<size_t>(std::min<uint64_t>(block_bytes_, size_ - index * block_bytes_));
}

bool StreamWindow::FetchBlock(uint64_t index, std::vector<uint8_t>& data) const {
  data.resize(BlockLength(index));
  return fetch_(index * block_bytes_, data.size(), data.data());
}

void StreamWindow::RunPrefetch(uint64_t index) {
  std::vector<uint8_t> data;
  const bool ok = FetchBlock(index, data);
  {
    std::lock_guard lock(mutex_);
    // A seek since it was asked for drops it.
    if (next_pending_ && next_.index == index) {
      next_.data = std::move(data);
      next_pending_ = false;
      next_failed_ = !ok;
    }
  }
  ready_.notify_all();
}

ssize_t StreamWindow::Read(uint8_t* buf, size_t len, uint64_t offset) {
  if (offset >= size_ || len == 0) {
    return 0;
  }
  len = static_cast<size_t>(std::min<uint64_t>(len, size_ - offset));
  size_t done = 0;
  while (done < len) {
    const uint64_t position = offset + done;
    const uint64_t index = position / block_bytes_;
    std::unique_lock lock(mutex_);
    if (current_.index != index) {
      const auto waited_from = std::chrono::steady_clock::now();
      if (next_.index == index) {
        ready_.wait(lock, [&] { return !next_pending_; });
      }
      if (next_.index == index && !next_failed_) {
        current_ = std::move(next_);
        next_ = {};
      } else {
        // A seek, or the read-ahead failed: this block is fetched here.
        next_ = {};
        next_pending_ = false;
        lock.unlock();
        Block block{index, {}};
        const bool ok = FetchBlock(index, block.data);
        lock.lock();
        if (!ok) {
          return done > 0 ? static_cast<ssize_t>(done) : -EIO;
        }
        current_ = std::move(block);
      }
      if (wait_us_ != nullptr) {
        wait_us_->fetch_add(static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::microseconds>(
                                                      std::chrono::steady_clock::now() - waited_from)
                                                      .count()));
      }
    }
    const size_t within = static_cast<size_t>(position - index * block_bytes_);
    const size_t count = std::min(len - done, current_.data.size() - within);
    std::memcpy(buf + done, current_.data.data() + within, count);
    done += count;
    // Ask for the block after this one, unless it is coming or this is the last.
    if (next_.index != index + 1 && index + 1 < BlockCount()) {
      next_ = {index + 1, {}};
      next_pending_ = true;
      next_failed_ = false;
      lock.unlock();
      queue_(index + 1);
    }
  }
  return static_cast<ssize_t>(len);
}

#if defined(__EMSCRIPTEN__)

namespace {

using wasmfs::backend_t;
using wasmfs::oflags_t;

std::atomic<uint64_t> g_requests{0};
std::atomic<uint64_t> g_bytes{0};
// Time game threads spent waiting for data in read(): for streams and for other files.
std::atomic<uint64_t> g_stream_wait_us{0};
std::atomic<uint64_t> g_file_wait_us{0};
std::atomic<uint64_t> g_bad_blocks{0};

// Read-ahead unit for streams: the opening movie plays at about 1.1 MiB/s, so a block lasts close to
// a second, which covers a round trip with room to spare.
constexpr size_t kStreamBlockBytes = 1u << 20;

class WaitTimer {
 public:
  explicit WaitTimer(std::atomic<uint64_t>& total) : total_(total), start_(emscripten_get_now()) {}
  ~WaitTimer() { total_.fetch_add(static_cast<uint64_t>((emscripten_get_now() - start_) * 1000.0)); }

 private:
  std::atomic<uint64_t>& total_;
  double start_;
};

// A request that doesn't complete in this long counts as a network error (and is retried).
constexpr uint32_t kRequestTimeoutMs = 30000;

// The page is told when requests start retrying and when none is any more
// (Module.onNetworkTrouble(true / false), on its main thread), so the player sees why the game has
// paused instead of a frozen picture.
// clang-format off
EM_JS(void, bd_network_trouble_js, (int on), {
  var hook = Module['onNetworkTrouble'];
  if (typeof hook !== 'function') {
    return;
  }
  try {
    hook(!!on);
  } catch (e) {
    err('onNetworkTrouble threw: ' + e);
  }
});
// clang-format on

std::atomic<int> g_retrying{0};

void TellPage(void* on) {
  bd_network_trouble_js(static_cast<int>(reinterpret_cast<intptr_t>(on)));
}

void NotifyNetworkTrouble(bool on) {
  void* arg = reinterpret_cast<void*>(static_cast<intptr_t>(on ? 1 : 0));
  if (emscripten_is_main_runtime_thread()) {
    TellPage(arg);
    return;
  }
  // Queued, not waited for: a game thread mustn't wait on the page.
  emscripten_proxy_async(emscripten_proxy_get_system_queue(), emscripten_main_runtime_thread_id(), TellPage, arg);
}

// Counts this request among those retrying while it lives, from its first failure.
class RetryingRequest {
 public:
  void Begin() {
    if (!counted_) {
      counted_ = true;
      if (g_retrying.fetch_add(1) == 0) {
        NotifyNetworkTrouble(true);
      }
    }
  }
  ~RetryingRequest() {
    if (counted_ && g_retrying.fetch_sub(1) == 1) {
      NotifyNetworkTrouble(false);
    }
  }

 private:
  bool counted_ = false;
};
constexpr uint64_t kMaxManifestFetchBytes = 4u << 20;

std::string ResponseHeaders(emscripten_fetch_t* fetch) {
  std::string headers(emscripten_fetch_get_response_headers_length(fetch) + 1, '\0');
  headers.resize(emscripten_fetch_get_response_headers(fetch, headers.data(), headers.size()));
  return headers;
}

// One synchronous request on this thread: method, url, optional Range header. check decides about
// the response, which take() then copies out. reload asks the browser to go to the server rather than
// its cache, and to replace what its cache holds (Chromium treats a request's "Cache-Control:
// no-cache" so): for a block that failed its hash, which the cache may keep as immutable.
template <typename Check, typename Take>
bool FetchWithRetries(const char* method, const std::string& url, const std::string& range, Check check, Take take,
                      bool reload = false) {
  const double first_try = emscripten_get_now();
  RetryingRequest retrying;
  for (unsigned attempt = 1;; ++attempt) {
    emscripten_fetch_attr_t attr;
    emscripten_fetch_attr_init(&attr);
    std::strcpy(attr.requestMethod, method);
    attr.attributes = EMSCRIPTEN_FETCH_LOAD_TO_MEMORY | EMSCRIPTEN_FETCH_SYNCHRONOUS;
    attr.timeoutMSecs = kRequestTimeoutMs;
    const char* headers[5] = {};
    size_t header = 0;
    if (!range.empty()) {
      headers[header++] = "Range";
      headers[header++] = range.c_str();
    }
    if (reload) {
      headers[header++] = "Cache-Control";
      headers[header++] = "no-cache";
    }
    if (header != 0) {
      attr.requestHeaders = headers;
    }
    emscripten_fetch_t* fetch = emscripten_fetch(&attr, url.c_str());
    FetchCheck result{FetchVerdict::kRetry, "request could not be made"};
    uint64_t got = 0;
    unsigned status = 0;
    if (fetch != nullptr) {
      got = fetch->numBytes;
      status = fetch->status;
      result = check(fetch);
      if (result.verdict == FetchVerdict::kOk) {
        take(fetch);
      }
      g_requests.fetch_add(1, std::memory_order_relaxed);
      g_bytes.fetch_add(got, std::memory_order_relaxed);
      emscripten_fetch_close(fetch);
    }
    if (result.verdict == FetchVerdict::kOk) {
      return true;
    }
    const auto elapsed_ms = static_cast<uint64_t>(emscripten_get_now() - first_try);
    const bool again = result.verdict == FetchVerdict::kRetry && KeepRetrying(attempt, elapsed_ms);
    std::fprintf(stderr, "web files: %s %s (%s) failed: %s (status %u, %llu bytes)%s\n", method, url.c_str(),
                 range.empty() ? "whole" : range.c_str(), result.reason, status, static_cast<unsigned long long>(got),
                 again ? ", retrying" : "");
    if (!again) {
      return false;
    }
    retrying.Begin();
    std::this_thread::sleep_for(std::chrono::milliseconds(RetryDelayMs(attempt)));
  }
}

// Bytes [offset, offset + length) of a file of file_size bytes into out (CheckRangeResponse).
bool FetchRange(const std::string& url, uint64_t file_size, uint64_t offset, size_t length, uint8_t* out,
                bool reload = false) {
  const std::string range = "bytes=" + std::to_string(offset) + "-" + std::to_string(offset + length - 1);
  return FetchWithRetries(
      "GET", url, range,
      [&](emscripten_fetch_t* fetch) {
        return CheckRangeResponse(fetch->status, FindHeader(ResponseHeaders(fetch), "Content-Range"), offset, length,
                                  fetch->numBytes, file_size);
      },
      [&](emscripten_fetch_t* fetch) {
        // A 206 holds just the range; a 200 (a small file sent whole) holds the file.
        const uint64_t start = fetch->status == 206 ? 0 : offset;
        std::memcpy(out, fetch->data + start, length);
      },
      reload);
}

// The whole of url into whole (CheckWholeResponse); reload as for FetchWithRetries.
bool FetchWhole(const std::string& url, uint64_t max_bytes, std::vector<uint8_t>& whole, bool reload = false) {
  return FetchWithRetries(
      "GET", url, "", [&](emscripten_fetch_t* fetch) { return CheckWholeResponse(fetch->status, fetch->numBytes, max_bytes); },
      [&](emscripten_fetch_t* fetch) { whole.assign(fetch->data, fetch->data + fetch->numBytes); }, reload);
}

// A run of a hashed file's blocks (platform/block_fetch.h) into out: one 200 of exactly length bytes
// at its block URL. reload as for FetchWithRetries.
bool FetchBlockRun(const std::string& versioned_url, const BlockRun& run, size_t length, uint8_t* out, bool reload) {
  return FetchWithRetries(
      "GET", BlockRunUrl(versioned_url, run.first, run.count), "",
      [&](emscripten_fetch_t* fetch) -> FetchCheck {
        const FetchCheck whole = CheckWholeResponse(fetch->status, fetch->numBytes, length);
        if (whole.verdict == FetchVerdict::kOk && fetch->numBytes != length) {
          return {FetchVerdict::kFail, "block run of the wrong length"};
        }
        return whole;
      },
      [&](emscripten_fetch_t* fetch) { std::memcpy(out, fetch->data, length); }, reload);
}

// Recently read blocks of hashed files, shared by all of them: small reads near each other (the
// norm, median 2 KiB) are served from here rather than from a request each.
constexpr uint64_t kBlockCacheBytes = 16u << 20;
BlockCache& SharedBlockCache() {
  static BlockCache& cache = *new BlockCache(kBlockCacheBytes);
  return cache;
}
std::atomic<uint64_t> g_next_file_id{1};

// Whether the server answers range requests for url, a file of size bytes, as a 206 for its first
// byte with that size: asked with HEAD, so a server that ignores Range sends no body either.
bool ProbeRanges(const std::string& url, uint64_t size) {
  return FetchWithRetries(
      "HEAD", url, "bytes=0-0",
      [&](emscripten_fetch_t* fetch) -> FetchCheck {
        if (IsRetryableStatus(fetch->status)) {
          return {FetchVerdict::kRetry, "network error or server busy"};
        }
        uint64_t first = 0, last = 0, total = 0;
        if (fetch->status != 206 ||
            !ParseContentRange(FindHeader(ResponseHeaders(fetch), "Content-Range"), first, last, total) ||
            first != 0 || last != 0) {
          return {FetchVerdict::kFail, "the server does not answer range requests"};
        }
        if (total != size) {
          return {FetchVerdict::kFail, "the server's size differs from the manifest's"};
        }
        return {FetchVerdict::kOk, ""};
      },
      [](emscripten_fetch_t*) {});
}

// Where a file's bytes come from: range requests; or, when the manifest gives the file's root, its
// 1 MiB blocks at URLs of their own (platform/block_fetch.h), checked against its block list
// (platform/block_hashes.h), which the first read fetches. Blocks are cached in memory, except a
// stream's, which are read once. Thread-safe: a stream's reader and the prefetch thread share one.
class GameFileSource {
 public:
  GameFileSource(std::string url, std::string list_url, uint64_t size, bool has_root, Digest root, bool stream)
      : url_(std::move(url)), list_url_(std::move(list_url)), size_(size), has_root_(has_root), root_(root),
        stream_(stream) {}

  // Bytes [offset, offset + length) into out, inside the file; false on failure.
  bool Read(uint64_t offset, size_t length, uint8_t* out) {
    if (!has_root_) {
      return FetchRange(url_, size_, offset, length, out);
    }
    const BlockHashes* hashes = Hashes();
    if (hashes == nullptr) {
      return false;
    }
    BlockCache* cache = stream_ ? nullptr : &SharedBlockCache();
    const BlockRunFetchFn fetch = [this](const BlockRun& run, size_t run_length, uint8_t* into) {
      return FetchBlockRun(url_, run, run_length, into, false);
    };
    uint64_t bad_block = UINT64_MAX;
    if (ReadThroughBlocks(id_, size_, *hashes, cache, offset, length, out, fetch, &bad_block)) {
      return true;
    }
    if (bad_block == UINT64_MAX) {
      return false;  // the fetch failed, and said why
    }
    // The bad bytes may be the browser's cached copy, kept as immutable: asked for once more from the
    // server, which also replaces the cached copy. Only a few times per file: a game may retry a failed
    // read without end, and bad bytes from the server would be fetched again each time.
    uint64_t bad_again = UINT64_MAX;
    bool recovered = false;
    const bool reloaded = reloads_.fetch_add(1, std::memory_order_relaxed) < kMaxReloadsPerFile;
    if (reloaded) {
      const BlockRunFetchFn reload = [this](const BlockRun& run, size_t run_length, uint8_t* into) {
        return FetchBlockRun(url_, run, run_length, into, true);
      };
      recovered = ReadThroughBlocks(id_, size_, *hashes, cache, offset, length, out, reload, &bad_again);
    }
    g_bad_blocks.fetch_add(1, std::memory_order_relaxed);
    const char* outcome = "not asked again";
    if (reloaded) {
      outcome = recovered ? "matches" : (bad_again == UINT64_MAX ? "fetch failed" : "doesn't match either");
    }
    Report("block " + std::to_string(bad_block) + " doesn't match its hash; from the server again: " + outcome);
    return recovered;
  }

  const std::string& url() const { return url_; }
  uint64_t size() const { return size_; }

 private:
  // The checked block list, fetched once; null (and fetched again next time) on failure. A list that
  // doesn't match the root is asked for again from the server, as a bad block is.
  const BlockHashes* Hashes() {
    std::lock_guard lock(mutex_);
    if (!loaded_) {
      const uint64_t bytes = HashBlockCount(size_) * kDigestBytes;
      std::vector<uint8_t> list;
      if (!FetchWhole(list_url_, bytes, list)) {
        return nullptr;
      }
      if (!hashes_.Assign(std::move(list), size_, root_)) {
        std::vector<uint8_t> again;
        const bool recovered = reloads_.fetch_add(1, std::memory_order_relaxed) < kMaxReloadsPerFile &&
                               FetchWhole(list_url_, bytes, again, true) && hashes_.Assign(std::move(again), size_, root_);
        Report(std::string("block list doesn't match the manifest's root; from the server again: ") +
               (recovered ? "matches" : "no match"));
        if (!recovered) {
          return nullptr;
        }
      }
      loaded_ = true;
    }
    return &hashes_;
  }

  // An integrity failure, on stderr. A game may retry a failed read without end: a few lines per
  // file say enough.
  void Report(const std::string& what) {
    const unsigned reported = reports_.fetch_add(1, std::memory_order_relaxed);
    if (reported < kMaxReportsPerFile) {
      std::fprintf(stderr, "web files: %s: %s%s\n", url_.c_str(), what.c_str(),
                   reported + 1 == kMaxReportsPerFile ? " (no more reports for this file)" : "");
    }
  }

  const std::string url_;
  const std::string list_url_;
  const uint64_t size_;
  const bool has_root_;
  const Digest root_;
  const bool stream_;  // read once: its blocks aren't cached
  const uint64_t id_ = g_next_file_id.fetch_add(1, std::memory_order_relaxed);
  static constexpr unsigned kMaxReportsPerFile = 3;
  static constexpr unsigned kMaxReloadsPerFile = 3;
  std::atomic<unsigned> reports_{0};
  std::atomic<unsigned> reloads_{0};
  std::mutex mutex_;
  bool loaded_ = false;  // hashes_ is set and no longer changes
  BlockHashes hashes_;
};

// A read-only file whose bytes are fetched on each read.
class RangeFile : public wasmfs::DataFile {
 public:
  RangeFile(mode_t mode, backend_t backend, std::shared_ptr<GameFileSource> source)
      : DataFile(mode, backend), source_(std::move(source)), size_(source_->size()) {}

 private:
  int open(oflags_t) override { return 0; }
  int close() override { return 0; }
  ssize_t read(uint8_t* buf, size_t len, off_t offset) override {
    if (offset < 0) {
      return -EINVAL;
    }
    if (static_cast<uint64_t>(offset) >= size_ || len == 0) {
      return 0;
    }
    len = static_cast<size_t>(std::min<uint64_t>(len, size_ - static_cast<uint64_t>(offset)));
    WaitTimer timer(g_file_wait_us);
    return source_->Read(static_cast<uint64_t>(offset), len, buf) ? static_cast<ssize_t>(len) : -EIO;
  }
  ssize_t write(const uint8_t*, size_t, off_t) override { return -EROFS; }
  int setSize(off_t) override { return -EROFS; }
  int flush() override { return 0; }
  off_t getSize() override { return static_cast<off_t>(size_); }

  std::shared_ptr<GameFileSource> source_;
  uint64_t size_;
};

// One thread fetches every stream's next block, in the order they are asked for (StreamWindow).
class Prefetcher {
 public:
  static Prefetcher& Get() {
    static Prefetcher& prefetcher = *new Prefetcher;
    return prefetcher;
  }

  void Queue(std::shared_ptr<StreamWindow> window, uint64_t index) {
    {
      std::lock_guard lock(mutex_);
      jobs_.emplace_back(std::move(window), index);
    }
    wake_.notify_one();
  }

 private:
  Prefetcher() {
    std::thread([this] { Run(); }).detach();
  }

  void Run() {
    while (true) {
      std::pair<std::shared_ptr<StreamWindow>, uint64_t> job;
      {
        std::unique_lock lock(mutex_);
        wake_.wait(lock, [this] { return !jobs_.empty(); });
        job = std::move(jobs_.front());
        jobs_.pop_front();
      }
      job.first->RunPrefetch(job.second);
    }
  }

  std::mutex mutex_;
  std::condition_variable wake_;
  std::deque<std::pair<std::shared_ptr<StreamWindow>, uint64_t>> jobs_;
};

// A stream (a movie, streamed music): read front to back while it plays, and far too large to keep.
// Its reads go through a StreamWindow, whose next block the Prefetcher fetches; nothing is cached.
class StreamFile : public wasmfs::DataFile {
 public:
  StreamFile(mode_t mode, backend_t backend, std::shared_ptr<GameFileSource> source) : DataFile(mode, backend) {
    const uint64_t size = source->size();
    window_ = std::make_shared<StreamWindow>(
        size, kStreamBlockBytes,
        [source = std::move(source)](uint64_t offset, size_t length, uint8_t* out) {
          return source->Read(offset, length, out);
        },
        [this](uint64_t index) { Prefetcher::Get().Queue(window_, index); }, &g_stream_wait_us);
  }

 private:
  int open(oflags_t) override { return 0; }
  int close() override { return 0; }
  ssize_t read(uint8_t* buf, size_t len, off_t offset) override {
    if (offset < 0) {
      return -EINVAL;
    }
    return window_->Read(buf, len, static_cast<uint64_t>(offset));
  }
  ssize_t write(const uint8_t*, size_t, off_t) override { return -EROFS; }
  int setSize(off_t) override { return -EROFS; }
  int flush() override { return 0; }
  off_t getSize() override { return static_cast<off_t>(window_->size()); }

  std::shared_ptr<StreamWindow> window_;
};

class RangeDirectory : public wasmfs::MemoryDirectory {
 public:
  RangeDirectory(mode_t mode, backend_t backend, std::string path)
      : MemoryDirectory(mode, backend), path_(std::move(path)) {}

 private:
  std::shared_ptr<wasmfs::DataFile> insertDataFile(const std::string& name, mode_t mode) override;
  std::shared_ptr<wasmfs::Directory> insertDirectory(const std::string& name, mode_t mode) override {
    auto child = std::make_shared<RangeDirectory>(mode, getBackend(), path_ + "/" + name);
    insertChild(name, child);
    return child;
  }

  std::string path_;  // "" for the mount point, "/dir/sub" below it
};

class RangeBackend : public wasmfs::Backend {
 public:
  // files: the manifest's entries by "/dir/name".
  RangeBackend(std::string base_url, std::unordered_map<std::string, ManifestEntry> files,
               std::vector<std::string> stream_prefixes)
      : base_url_(std::move(base_url)), files_(std::move(files)), stream_prefixes_(std::move(stream_prefixes)) {}

  std::shared_ptr<wasmfs::DataFile> createFile(mode_t) override { return nullptr; }
  std::shared_ptr<wasmfs::Directory> createDirectory(mode_t mode) override {
    return std::make_shared<RangeDirectory>(mode, this, "");
  }
  std::shared_ptr<wasmfs::Symlink> createSymlink(std::string) override { return nullptr; }

  // The file the manifest lists at path ("/dir/name"), or null: nothing else can be made here.
  std::shared_ptr<wasmfs::DataFile> CreateListedFile(const std::string& path, mode_t mode) {
    const auto it = files_.find(path);
    if (it == files_.end()) {
      return nullptr;
    }
    const ManifestEntry& entry = it->second;
    Digest root{};
    const bool has_root = !entry.root.empty();
    if (has_root && !ParseHexDigest(entry.root, root)) {
      return nullptr;  // ParseManifest checked it already
    }
    bool stream = false;
    for (const std::string& prefix : stream_prefixes_) {
      stream = stream || path.compare(1, prefix.size(), prefix) == 0;
    }
    auto source = std::make_shared<GameFileSource>(GameFileUrl(base_url_, path, entry.root),
                                                   has_root ? BlockListUrl(base_url_, path, entry.root) : "",
                                                   entry.size, has_root, root, stream);
    if (stream) {
      return std::make_shared<StreamFile>(mode, this, std::move(source));
    }
    return std::make_shared<RangeFile>(mode, this, std::move(source));
  }

 private:
  std::string base_url_;
  std::unordered_map<std::string, ManifestEntry> files_;
  std::vector<std::string> stream_prefixes_;  // "movie/": files read as streams
};

std::shared_ptr<wasmfs::DataFile> RangeDirectory::insertDataFile(const std::string& name, mode_t mode) {
  auto child = static_cast<RangeBackend*>(getBackend())->CreateListedFile(path_ + "/" + name, mode);
  if (child != nullptr) {
    insertChild(name, child);
  }
  return child;
}

bool MakeParents(const std::string& root, const std::string& path) {
  for (size_t slash = path.find('/'); slash != std::string::npos; slash = path.find('/', slash + 1)) {
    const std::string dir = root + "/" + path.substr(0, slash);
    // Writable: WASMFS checks the parent's write permission as each file is made in it. The files
    // are read-only, and the backend writes nothing.
    if (mkdir(dir.c_str(), 0755) != 0 && errno != EEXIST) {
      return false;
    }
  }
  return true;
}

}  // namespace

bool MountGameFiles(const char* mount_point, const char* base_url, std::vector<std::string> stream_prefixes) {
  if (emscripten_is_main_browser_thread()) {
    std::fprintf(stderr, "web files: must mount from a worker (synchronous requests)\n");
    return false;
  }
  const std::string base = base_url;
  std::vector<uint8_t> manifest_bytes;
  if (!FetchWhole(base + "/manifest.txt", kMaxManifestFetchBytes, manifest_bytes)) {
    return false;
  }
  std::vector<ManifestEntry> entries;
  std::string error;
  const std::string_view text(reinterpret_cast<const char*>(manifest_bytes.data()), manifest_bytes.size());
  if (!ParseManifest(text, entries, error) || entries.empty()) {
    std::fprintf(stderr, "web files: manifest: %s\n", error.empty() ? "no files listed" : error.c_str());
    return false;
  }
  // Files without a root are read with range requests, so a server without them is refused here, on
  // the largest such file, rather than sending whole files later. Hashed files are read by block URLs.
  const ManifestEntry* largest = nullptr;
  for (const ManifestEntry& entry : entries) {
    if (entry.root.empty() && (largest == nullptr || entry.size > largest->size)) {
      largest = &entry;
    }
  }
  if (largest != nullptr && largest->size > 0 && !ProbeRanges(GameFileUrl(base, "/" + largest->path, ""), largest->size)) {
    return false;
  }
  std::unordered_map<std::string, ManifestEntry> files;
  for (const ManifestEntry& entry : entries) {
    files.emplace("/" + entry.path, entry);
  }
  wasmfs::backend_t backend = wasmfs::wasmFS.addBackend(std::make_unique<RangeBackend>(base, std::move(files), std::move(stream_prefixes)));
  // The C API names the same Backend through an opaque handle type.
  if (wasmfs_create_directory(const_cast<char*>(mount_point), 0755, reinterpret_cast<::backend_t>(backend)) != 0) {
    std::fprintf(stderr, "web files: cannot mount %s\n", mount_point);
    return false;
  }
  const std::string root = mount_point;
  for (const ManifestEntry& entry : entries) {
    const std::string path = root + "/" + entry.path;
    int fd = -1;
    if (MakeParents(root, entry.path)) {
      fd = open(path.c_str(), O_CREAT | O_EXCL | O_RDONLY, 0444);
    }
    if (fd < 0) {
      std::fprintf(stderr, "web files: cannot create %s: %s\n", entry.path.c_str(), std::strerror(errno));
      return false;
    }
    close(fd);
  }
  std::printf("web files: %zu files under %s from %s\n", entries.size(), mount_point, base_url);
  return true;
}

void ReportGameFileTraffic() {
  std::printf("web files: %llu requests, %.1f MiB so far; reads waited %.2f s (streams %.2f s); %llu bad blocks\n",
              static_cast<unsigned long long>(g_requests.load(std::memory_order_relaxed)),
              g_bytes.load(std::memory_order_relaxed) / 1048576.0,
              (g_file_wait_us.load() + g_stream_wait_us.load()) / 1e6, g_stream_wait_us.load() / 1e6,
              static_cast<unsigned long long>(g_bad_blocks.load(std::memory_order_relaxed)));
}

#endif

}  // namespace bd::platform
