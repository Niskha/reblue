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
// "<size> sha256-64k:<root> <path>" per line), and a read is made by synchronous requests on the
// calling thread: game threads are workers, where synchronous requests are allowed, so nothing
// waits on the page's main thread and no proxy thread is needed. Each file is read as fixed 1 MiB
// block URLs (<path>?v=<root>&b=<n>, cached by the browser as immutable; runs of up to 8,
// platform/block_fetch.h), each checked against the file's block list of 64 KiB hashes
// (platform/block_hashes.h); a manifest that leaves out a file's root is refused. The manifest and
// every response are untrusted: paths are validated, URLs percent-encoded, and a response must hold
// exactly the bytes asked for.
#include "platform/web_files.h"

#include <algorithm>
#include <cerrno>
#include <charconv>
#include <chrono>
#include <cstring>
#include <unordered_set>

#if defined(__EMSCRIPTEN__)
#include <emscripten/em_js.h>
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

}  // namespace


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

TaskThread::TaskThread(std::function<void()> on_idle, std::chrono::milliseconds idle_period)
    : on_idle_(std::move(on_idle)), idle_period_(idle_period), thread_([this] { Run(); }) {}

TaskThread::~TaskThread() {
  {
    std::lock_guard lock(mutex_);
    stopping_ = true;
  }
  wake_.notify_all();
  thread_.join();
}

void TaskThread::Post(std::function<void()> job) {
  {
    std::lock_guard lock(mutex_);
    jobs_.push_back(std::move(job));
  }
  wake_.notify_one();
}

void TaskThread::Run() {
  std::unique_lock lock(mutex_);
  while (true) {
    const auto ready = [this] { return stopping_ || !jobs_.empty(); };
    if (on_idle_ && idle_period_.count() > 0) {
      if (!wake_.wait_for(lock, idle_period_, ready)) {
        lock.unlock();
        on_idle_();
        lock.lock();
        continue;
      }
    } else {
      wake_.wait(lock, ready);
    }
    if (jobs_.empty()) {
      return;  // stopping, every posted job done
    }
    std::function<void()> job = std::move(jobs_.front());
    jobs_.pop_front();
    lock.unlock();
    job();
    lock.lock();
  }
}

BlockRunFetchFn ServeEarlyRun(BlockRun run, std::vector<uint8_t> bytes, BlockRunFetchFn fetch) {
  auto early = std::make_shared<std::vector<uint8_t>>(std::move(bytes));
  auto served = std::make_shared<std::atomic<bool>>(false);
  return [run, early, served, fetch = std::move(fetch)](const BlockRun& wanted, std::span<const FetchPiece> pieces) {
    if (wanted.first == run.first && wanted.count == run.count && PiecesBytes(pieces) == early->size() &&
        !served->exchange(true)) {
      return CopyIntoPieces(pieces, early->data(), early->size());
    }
    return fetch(wanted, pieces);
  };
}

bool ReloadBudget::Take(uint64_t key) {
  std::lock_guard lock(mutex_);
  const auto it = taken_.find(key);
  if (it == taken_.end()) {
    if (taken_.size() >= kMaxKeys) {
      return false;
    }
    taken_.emplace(key, 1);
    return true;
  }
  if (it->second >= kPerKey) {
    return false;
  }
  ++it->second;
  return true;
}

bool ReloadBudget::ConfirmBad(uint64_t key) {
  std::lock_guard lock(mutex_);
  const auto it = confirmed_.find(key);
  if (it == confirmed_.end()) {
    if (confirmed_.size() >= kMaxKeys) {
      return false;
    }
    if (kConfirmations > 1) {
      confirmed_.emplace(key, 1);
      return false;
    }
  } else if (++it->second < kConfirmations) {
    return false;
  }
  return bad_.insert(key).second;
}

bool ReloadBudget::KnownBad(uint64_t key) {
  std::lock_guard lock(mutex_);
  return bad_.count(key) != 0;
}

bool ReloadBudget::AnyKnownBad(uint64_t first, uint64_t last) {
  std::lock_guard lock(mutex_);
  const auto it = bad_.lower_bound(first);
  return it != bad_.end() && *it <= last;
}

size_t StreamBlockBytes(std::string_view path) {
  return path.starts_with("movie/") ? kMovieStreamBlockBytes : kStreamBlockBytes;
}

void StreamWaitStats::Add(uint64_t waited_us, bool opening) {
  wait_us.fetch_add(waited_us, std::memory_order_relaxed);
  if (opening) {
    return;
  }
  if (waited_us >= kStreamStallUs) {
    stalls.fetch_add(1, std::memory_order_relaxed);
  }
  uint64_t longest = longest_us.load(std::memory_order_relaxed);
  while (waited_us > longest && !longest_us.compare_exchange_weak(longest, waited_us, std::memory_order_relaxed)) {
  }
}

StreamWindow::StreamWindow(uint64_t size, size_t block_bytes, FetchRangeFn fetch, QueuePrefetchFn queue,
                           StreamWaitStats* stats)
    : size_(size), block_bytes_(block_bytes), fetch_(std::move(fetch)), queue_(std::move(queue)), stats_(stats) {}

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
      const bool opening = current_.index == UINT64_MAX;
      const auto waited_from = std::chrono::steady_clock::now();
      // Counted as waiting from here until the block is the current one (or the read fails).
      struct Waiting {
        std::atomic<int>* count;
        explicit Waiting(std::atomic<int>* c) : count(c) {
          if (count != nullptr) count->fetch_add(1, std::memory_order_relaxed);
        }
        ~Waiting() {
          if (count != nullptr) count->fetch_sub(1, std::memory_order_relaxed);
        }
      } waiting(stats_ != nullptr ? &stats_->waiting : nullptr);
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
      if (stats_ != nullptr) {
        stats_->Add(static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::microseconds>(
                                              std::chrono::steady_clock::now() - waited_from)
                                              .count()),
                    opening);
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
StreamWaitStats g_stream_waits;
std::atomic<uint64_t> g_file_wait_us{0};
std::atomic<int> g_file_reads_waiting{0};  // ordinary (non-stream) reads in progress
std::atomic<uint64_t> g_bad_blocks{0};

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

// A game file the server keeps sending wrong (ReloadBudget::ConfirmBad): nothing this session can read
// it, so the page is told once per file (Module.onGameDataBroken(path), on its main thread) rather than
// leave the game retrying behind a frozen picture.
// clang-format off
EM_JS(void, bd_game_data_broken_js, (const char* url), {
  var hook = Module['onGameDataBroken'];
  if (typeof hook !== 'function') {
    return;
  }
  try {
    hook(UTF8ToString(url >>> 0));
  } catch (e) {
    err('onGameDataBroken threw: ' + e);
  }
});
// clang-format on

void TellPageBroken(void* url) {
  std::unique_ptr<std::string> owned(static_cast<std::string*>(url));
  bd_game_data_broken_js(owned->c_str());
}

void NotifyGameDataBroken(const std::string& url) {
  auto* copy = new std::string(url);
  if (emscripten_is_main_runtime_thread()) {
    TellPageBroken(copy);
    return;
  }
  emscripten_proxy_async(emscripten_proxy_get_system_queue(), emscripten_main_runtime_thread_id(), TellPageBroken, copy);
}

// A game file's first read (GameFileSource::Hashes), told to the page by its block list's URL
// (Module.reblueWarm(url), on its main thread), so the page can fetch what the game will read next
// (web/reblue/warm.mjs, decision 0019). A queued call: the page's thread takes none of the SDK's locks.
// clang-format off
EM_JS(void, bd_file_opened_js, (const char* url), {
  var hook = Module['reblueWarm'];
  if (typeof hook !== 'function') {
    return;
  }
  try {
    hook(UTF8ToString(url >>> 0));
  } catch (e) {
    err('reblueWarm threw: ' + e);
  }
});
// clang-format on

void TellPageOpened(void* url) {
  std::unique_ptr<std::string> owned(static_cast<std::string*>(url));
  bd_file_opened_js(owned->c_str());
}

void NotifyFileOpened(const std::string& list_url) {
  auto* copy = new std::string(list_url);
  if (emscripten_is_main_runtime_thread()) {
    TellPageOpened(copy);
    return;
  }
  emscripten_proxy_async(emscripten_proxy_get_system_queue(), emscripten_main_runtime_thread_id(), TellPageOpened, copy);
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

// One synchronous GET by the worker's own XMLHttpRequest, with a timeout. Emscripten's fetch sets no
// timeout on a synchronous request (its library: "if(!fetchAttrSynchronous)xhr.timeout=..."), so a
// request that never answers held the game's thread for as long as the browser kept the connection
// (checked with serve-local.py --faults stall=...,stall-seconds=35: reads waited the whole 35 s). The
// XHR standard forbids a synchronous request's timeout on a page only; these run on workers. The body
// goes into pieces, count of them (address and length pairs of 32-bit words: FetchPiece), in order,
// when it fits them all; *received is its length either way. Returns the status: 0 for no answer (a
// network error, the timeout). reload: "Cache-Control: no-cache", which makes the browser go to the
// server and replace what its cache holds (for a block that failed its hash, which the cache may keep
// as immutable). Pointers are made unsigned: the heap passes 2 GiB.
// clang-format off
EM_JS(int, bd_web_get_js, (const char* url, int reload, int timeout_ms, const uint32_t* pieces, int count, double* received), {
  url >>>= 0;
  pieces >>>= 0;
  received >>>= 0;
  var xhr = new XMLHttpRequest();
  var body = null;
  try {
    xhr.open('GET', UTF8ToString(url), false);
    xhr.responseType = 'arraybuffer';
    xhr.timeout = timeout_ms;
    if (reload) {
      xhr.setRequestHeader('Cache-Control', 'no-cache');
    }
    xhr.send();
    body = xhr.response ? new Uint8Array(xhr.response) : new Uint8Array(0);
  } catch (e) {
    HEAPF64[received >>> 3] = 0;
    return 0;
  }
  HEAPF64[received >>> 3] = body.length;
  var capacity = 0;
  for (var i = 0; i < count; i++) {
    capacity += HEAPU32[(pieces >>> 2) + 2 * i + 1];
  }
  if (body.length <= capacity) {
    var at = 0;
    for (var i = 0; i < count && at < body.length; i++) {
      var length = Math.min(HEAPU32[(pieces >>> 2) + 2 * i + 1], body.length - at);
      HEAPU8.set(body.subarray(at, at + length), HEAPU32[(pieces >>> 2) + 2 * i]);
      at += length;
    }
  }
  return xhr.status;
});
// clang-format on

// GET url into pieces (PiecesBytes of them, which check is to hold the body to), tried again while
// check says kRetry and the retry budget lasts. check decides from the status and the body's length;
// *received gets the length of the body kept.
template <typename Check>
bool FetchWithRetries(const std::string& url, std::span<const FetchPiece> pieces, uint64_t* received, Check check,
                      bool reload = false) {
  // For bd_web_get_js: each piece as its address and length, 32-bit words (wasm32 addresses).
  std::vector<uint32_t> words(pieces.size() * 2);
  for (size_t i = 0; i < pieces.size(); ++i) {
    if (pieces[i].length > UINT32_MAX) {
      return false;
    }
    words[2 * i] = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(pieces[i].data));
    words[2 * i + 1] = static_cast<uint32_t>(pieces[i].length);
  }
  const double first_try = emscripten_get_now();
  RetryingRequest retrying;
  for (unsigned attempt = 1;; ++attempt) {
    double got_bytes = 0;
    const unsigned status = static_cast<unsigned>(
        bd_web_get_js(url.c_str(), reload ? 1 : 0, static_cast<int>(kRequestTimeoutMs), words.data(),
                      static_cast<int>(pieces.size()), &got_bytes));
    const uint64_t got = static_cast<uint64_t>(got_bytes);
    g_requests.fetch_add(1, std::memory_order_relaxed);
    g_bytes.fetch_add(got, std::memory_order_relaxed);
    const FetchCheck result = check(status, got);
    if (result.verdict == FetchVerdict::kOk) {
      *received = got;
      return true;
    }
    const auto elapsed_ms = static_cast<uint64_t>(emscripten_get_now() - first_try);
    const bool again = result.verdict == FetchVerdict::kRetry && KeepRetrying(attempt, elapsed_ms);
    std::fprintf(stderr, "web files: GET %s failed: %s (status %u, %llu bytes)%s\n", url.c_str(), result.reason, status,
                 static_cast<unsigned long long>(got), again ? ", retrying" : "");
    if (!again) {
      return false;
    }
    retrying.Begin();
    std::this_thread::sleep_for(std::chrono::milliseconds(RetryDelayMs(attempt)));
  }
}

// The whole of url into whole (CheckWholeResponse); reload as for bd_web_get_js.
bool FetchWhole(const std::string& url, uint64_t max_bytes, std::vector<uint8_t>& whole, bool reload = false) {
  whole.resize(static_cast<size_t>(max_bytes));
  uint64_t received = 0;
  const FetchPiece piece{whole.data(), whole.size()};
  const bool ok = FetchWithRetries(
      url, {&piece, 1}, &received,
      [&](unsigned status, uint64_t got) { return CheckWholeResponse(status, got, max_bytes); }, reload);
  whole.resize(ok ? static_cast<size_t>(received) : 0);
  return ok;
}

// A run of a hashed file's blocks (platform/block_fetch.h) into pieces: one 200 of exactly their
// length at its block URL. reload as for bd_web_get_js.
bool FetchBlockRun(const std::string& versioned_url, const BlockRun& run, std::span<const FetchPiece> pieces,
                   bool reload) {
  const size_t length = PiecesBytes(pieces);
  uint64_t received = 0;
  return FetchWithRetries(
      BlockRunUrl(versioned_url, run.first, run.count), pieces, &received,
      [&](unsigned status, uint64_t got) -> FetchCheck {
        const FetchCheck whole = CheckWholeResponse(status, got, length);
        if (whole.verdict == FetchVerdict::kOk && got != length) {
          return {FetchVerdict::kFail, "block run of the wrong length"};
        }
        return whole;
      },
      reload);
}

// Block lists are fetched on this thread while the first read of their file fetches its first run
// (GameFileSource::Hashes). Idle, it prints the traffic every 30 s while it changes
// (ReportGameFileTraffic), so the log and bug reports show reads that waited and streams that stalled.
TaskThread& ListThread() {
  static TaskThread& thread = *new TaskThread(
      [] {
        static uint64_t reported = 0;
        const uint64_t now = g_requests.load(std::memory_order_relaxed);
        if (now != reported) {
          reported = now;
          ReportGameFileTraffic();
        }
      },
      std::chrono::seconds(30));
  return thread;
}

// Recently read blocks of hashed files, shared by all of them: small reads near each other (the
// norm, median 2 KiB) are served from here rather than from a request each.
constexpr uint64_t kBlockCacheBytes = 16u << 20;
BlockCache& SharedBlockCache() {
  static BlockCache& cache = *new BlockCache(kBlockCacheBytes);
  return cache;
}
std::atomic<uint64_t> g_next_file_id{1};

// Where a file's bytes come from: its 1 MiB blocks at URLs of their own (platform/block_fetch.h),
// checked against its block list (platform/block_hashes.h), which the first read fetches. Blocks are cached in memory, except a
// stream's, which are read once. Thread-safe: a stream's reader and the prefetch thread share one.
class GameFileSource {
 public:
  GameFileSource(std::string url, std::string list_url, uint64_t size, Digest root, bool stream)
      : url_(std::move(url)), list_url_(std::move(list_url)), size_(size), root_(root), stream_(stream) {}

  // Bytes [offset, offset + length) into out, inside the file; false on failure.
  bool Read(uint64_t offset, size_t length, uint8_t* out) {
    // What the server is known to send wrong fails at once (ReloadBudget::ConfirmBad), without a request.
    if (length > 0 && (reloads_.KnownBad(ReloadBudget::kListKey) ||
                       reloads_.AnyKnownBad(offset / kHashBlockBytes, (offset + length - 1) / kHashBlockBytes))) {
      return false;
    }
    BlockCache* cache = stream_ ? nullptr : &SharedBlockCache();
    BlockRunFetchFn fetch = [this](const BlockRun& run, std::span<const FetchPiece> pieces) {
      return FetchBlockRun(url_, run, pieces, false);
    };
    const BlockHashes* hashes = Hashes(offset, length, cache, fetch);
    if (hashes == nullptr) {
      return false;
    }
    uint64_t bad_block = UINT64_MAX;
    if (ReadThroughBlocks(id_, size_, *hashes, cache, offset, length, out, fetch, &bad_block)) {
      return true;
    }
    if (bad_block == UINT64_MAX) {
      return false;  // the fetch failed, and said why
    }
    // The bad bytes may be the browser's cached copy, kept as immutable: asked for once more from the
    // server, which also replaces the cached copy. A few times per block (ReloadBudget): a game may
    // retry a failed read without end, and bad bytes from the server would be fetched again each time.
    uint64_t bad_again = UINT64_MAX;
    bool recovered = false;
    const bool reloaded = reloads_.Take(bad_block);
    if (reloaded) {
      const BlockRunFetchFn reload = [this](const BlockRun& run, std::span<const FetchPiece> pieces) {
        return FetchBlockRun(url_, run, pieces, true);
      };
      recovered = ReadThroughBlocks(id_, size_, *hashes, cache, offset, length, out, reload, &bad_again);
      if (!recovered && bad_again != UINT64_MAX && reloads_.ConfirmBad(bad_again)) {  // wrong from the server itself
        TellBroken();
      }
    }
    g_bad_blocks.fetch_add(1, std::memory_order_relaxed);
    const char* outcome = "not asked again";
    if (reloaded) {
      outcome = recovered ? "matches" : (bad_again == UINT64_MAX ? "fetch failed" : "doesn't match either");
    }
    Report("block " + std::to_string(bad_block) + " doesn't match its hash; from the server again: " + outcome, !recovered);
    return recovered;
  }

  const std::string& url() const { return url_; }
  uint64_t size() const { return size_; }

 private:
  // The checked block list, fetched once; null (and fetched again next time) on failure. A list that
  // doesn't match the root is asked for again from the server, as a bad block is. The first read
  // fetches the list on the list thread while it fetches its own first run here, so opening a file
  // costs one round trip rather than two (a scene's load opens about 50 files one after another);
  // fetch then serves that run, which ReadThroughBlocks checks against the list as any other.
  const BlockHashes* Hashes(uint64_t offset, size_t length, BlockCache* cache, BlockRunFetchFn& fetch) {
    std::lock_guard lock(mutex_);
    if (!loaded_) {
      if (!told_page_) {
        told_page_ = true;
        NotifyFileOpened(list_url_);
      }
      const uint64_t bytes = HashBlockCount(size_) * kDigestBytes;
      auto list_job = std::make_shared<ListJob>();
      ListThread().Post([list_job, url = list_url_, bytes] {
        std::vector<uint8_t> fetched;
        const bool ok = FetchWhole(url, bytes, fetched);
        {
          std::lock_guard job_lock(list_job->mutex);
          list_job->ok = ok;
          list_job->list = std::move(fetched);
          list_job->done = true;
        }
        list_job->ready.notify_all();
      });
      const std::vector<BlockRun> runs = PlanBlockRuns(offset, length, size_, [&](uint64_t index) {
        return cache != nullptr && cache->Find(id_, index) != nullptr;
      });
      if (!runs.empty()) {
        std::vector<uint8_t> early(static_cast<size_t>(BlockRunBytes(runs.front(), size_)));
        // A failed early fetch is no failure: ReadThroughBlocks asks for the run again, and says why.
        const FetchPiece piece{early.data(), early.size()};
        if (FetchBlockRun(url_, runs.front(), {&piece, 1}, false)) {
          fetch = ServeEarlyRun(runs.front(), std::move(early), std::move(fetch));
        }
      }
      std::vector<uint8_t> list;
      {
        std::unique_lock job_lock(list_job->mutex);
        list_job->ready.wait(job_lock, [&] { return list_job->done; });
        if (!list_job->ok) {
          return nullptr;
        }
        list = std::move(list_job->list);
      }
      if (!hashes_.Assign(std::move(list), size_, root_)) {
        std::vector<uint8_t> again;
        const bool asked = reloads_.Take(ReloadBudget::kListKey) && FetchWhole(list_url_, bytes, again, true);
        const bool recovered = asked && hashes_.Assign(std::move(again), size_, root_);
        if (asked && !recovered && reloads_.ConfirmBad(ReloadBudget::kListKey)) {  // wrong from the server itself
          TellBroken();
        }
        Report(std::string("block list doesn't match the manifest's root; from the server again: ") +
                   (recovered ? "matches" : "no match"),
               !recovered);
        if (!recovered) {
          return nullptr;
        }
      }
      loaded_ = true;
    }
    return &hashes_;
  }

  // The page is told the first time any part of this file becomes known bad.
  void TellBroken() {
    if (!told_broken_.exchange(true)) {
      std::fprintf(stderr, "web files: %s: the server keeps sending it wrong; its reads fail from now on\n", url_.c_str());
      NotifyGameDataBroken(url_);
    }
  }

  // An integrity failure, on stderr: recovered, or failed (the read fails). A game may retry a failed
  // read without end: a few lines of each per file say enough, and failures are counted apart, so
  // recoveries never hide one.
  void Report(const std::string& what, bool failed) {
    std::atomic<unsigned>& count = failed ? failure_reports_ : recovery_reports_;
    const unsigned reported = count.fetch_add(1, std::memory_order_relaxed);
    if (reported < kMaxReportsPerFile) {
      std::fprintf(stderr, "web files: %s: %s%s\n", url_.c_str(), what.c_str(),
                   reported + 1 == kMaxReportsPerFile ? (failed ? " (no more failures reported for this file)"
                                                                 : " (no more recoveries reported for this file)")
                                                      : "");
    }
  }

  // A block list fetched on the list thread.
  struct ListJob {
    std::mutex mutex;
    std::condition_variable ready;
    bool done = false;
    bool ok = false;
    std::vector<uint8_t> list;
  };

  const std::string url_;
  const std::string list_url_;
  const uint64_t size_;
  const Digest root_;
  const bool stream_;  // read once: its blocks aren't cached
  const uint64_t id_ = g_next_file_id.fetch_add(1, std::memory_order_relaxed);
  static constexpr unsigned kMaxReportsPerFile = 3;  // of recoveries, and of failures
  std::atomic<unsigned> recovery_reports_{0};
  std::atomic<unsigned> failure_reports_{0};
  std::atomic<bool> told_broken_{false};
  ReloadBudget reloads_;
  std::mutex mutex_;
  bool loaded_ = false;  // hashes_ is set and no longer changes
  bool told_page_ = false;  // the page was told of the first read (NotifyFileOpened), once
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
    // In progress, for the page's loading bar: a read served from the cache lasts microseconds, so
    // the page's sampling sees only reads that wait on the network.
    g_file_reads_waiting.fetch_add(1, std::memory_order_relaxed);
    const bool ok = source_->Read(static_cast<uint64_t>(offset), len, buf);
    g_file_reads_waiting.fetch_sub(1, std::memory_order_relaxed);
    return ok ? static_cast<ssize_t>(len) : -EIO;
  }
  ssize_t write(const uint8_t*, size_t, off_t) override { return -EROFS; }
  int setSize(off_t) override { return -EROFS; }
  int flush() override { return 0; }
  off_t getSize() override { return static_cast<off_t>(size_); }

  std::shared_ptr<GameFileSource> source_;
  uint64_t size_;
};

// Streams' next blocks are fetched on two threads, in the order asked for (StreamWindow): one for
// movies and one for other streams, so streamed music never queues in front of a cutscene's block.
TaskThread& PrefetchThread(bool movie) {
  static TaskThread& movies = *new TaskThread;
  static TaskThread& others = *new TaskThread;
  return movie ? movies : others;
}

// A stream (a movie, streamed music): read front to back while it plays, and far too large to keep.
// Its reads go through a StreamWindow, whose next block a prefetch thread fetches; nothing is cached.
class StreamFile : public wasmfs::DataFile {
 public:
  // block_bytes: StreamBlockBytes of its path; movie: its read-ahead goes on the movies' thread.
  StreamFile(mode_t mode, backend_t backend, std::shared_ptr<GameFileSource> source, size_t block_bytes, bool movie)
      : DataFile(mode, backend) {
    const uint64_t size = source->size();
    window_ = std::make_shared<StreamWindow>(
        size, block_bytes,
        [source = std::move(source)](uint64_t offset, size_t length, uint8_t* out) {
          return source->Read(offset, length, out);
        },
        [this, movie](uint64_t index) {
          PrefetchThread(movie).Post([window = window_, index] { window->RunPrefetch(index); });
        },
        &g_stream_waits);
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
    if (!ParseHexDigest(entry.root, root)) {
      return nullptr;  // MountGameFiles refused a manifest without every root
    }
    bool stream = false;
    for (const std::string& prefix : stream_prefixes_) {
      stream = stream || path.compare(1, prefix.size(), prefix) == 0;
    }
    auto source = std::make_shared<GameFileSource>(GameFileUrl(base_url_, path, entry.root),
                                                   BlockListUrl(base_url_, path, entry.root), entry.size, root, stream);
    if (stream) {
      const std::string_view relative = std::string_view(path).substr(1);
      return std::make_shared<StreamFile>(mode, this, std::move(source), StreamBlockBytes(relative),
                                          relative.starts_with("movie/"));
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
  // Every file is read as checked blocks, so every file needs its root: a deployment's manifest gives
  // them all (scripts/make-r2-layout.py, scripts/serve-local.py).
  for (const ManifestEntry& entry : entries) {
    if (entry.root.empty()) {
      std::fprintf(stderr, "web files: manifest: %s has no root (sha256-64k:...)\n", entry.path.c_str());
      return false;
    }
  }
  std::unordered_map<std::string, ManifestEntry> files;
  for (const ManifestEntry& entry : entries) {
    files.emplace("/" + entry.path, entry);
  }
  // The backend's threads start now, from the thread pool, rather than on a file's first read.
  ListThread();
  PrefetchThread(true);
  PrefetchThread(false);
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

int GameReadsWaiting() {
  return g_file_reads_waiting.load(std::memory_order_relaxed) + g_stream_waits.waiting.load(std::memory_order_relaxed);
}

double GameBytesReceived() { return static_cast<double>(g_bytes.load(std::memory_order_relaxed)); }

GameFileTraffic GameTraffic() {
  GameFileTraffic traffic;
  traffic.requests = g_requests.load(std::memory_order_relaxed);
  traffic.bytes = GameBytesReceived();
  traffic.waiting = GameReadsWaiting();
  traffic.waited_s = (g_file_wait_us.load(std::memory_order_relaxed) + g_stream_waits.wait_us.load(std::memory_order_relaxed)) / 1e6;
  traffic.stalls = g_stream_waits.stalls.load(std::memory_order_relaxed);
  traffic.longest_stall_ms = g_stream_waits.longest_us.load(std::memory_order_relaxed) / 1e3;
  traffic.bad_blocks = g_bad_blocks.load(std::memory_order_relaxed);
  return traffic;
}

void ReportGameFileTraffic() {
  const GameFileTraffic traffic = GameTraffic();
  std::printf(
      "web files: %llu requests, %.1f MiB so far; reads waited %.2f s (streams %.2f s); stream stalls %llu (longest "
      "%.0f ms); %llu bad blocks\n",
      static_cast<unsigned long long>(traffic.requests), traffic.bytes / 1048576.0, traffic.waited_s,
      g_stream_waits.wait_us.load() / 1e6, static_cast<unsigned long long>(traffic.stalls), traffic.longest_stall_ms,
      static_cast<unsigned long long>(traffic.bad_blocks));
}

#endif

}  // namespace bd::platform

#if defined(__EMSCRIPTEN__)
// The page samples these for its loading bars (page.js): reads waiting now, game data received.
extern "C" EMSCRIPTEN_KEEPALIVE int bd_web_files_waiting() { return bd::platform::GameReadsWaiting(); }
extern "C" EMSCRIPTEN_KEEPALIVE double bd_web_files_bytes() { return bd::platform::GameBytesReceived(); }
// The frame rate counter's network level (page.js): 0 requests, 1 bytes, 2 reads waiting now, 3 seconds
// reads waited, 4 stream stalls, 5 the longest stall in ms, 6 bad blocks; 0 for anything else.
extern "C" EMSCRIPTEN_KEEPALIVE double bd_web_files_traffic(int figure) {
  const bd::platform::GameFileTraffic t = bd::platform::GameTraffic();
  switch (figure) {
    case 0: return static_cast<double>(t.requests);
    case 1: return t.bytes;
    case 2: return t.waiting;
    case 3: return t.waited_s;
    case 4: return static_cast<double>(t.stalls);
    case 5: return t.longest_stall_ms;
    case 6: return static_cast<double>(t.bad_blocks);
    default: return 0;
  }
}
#endif
