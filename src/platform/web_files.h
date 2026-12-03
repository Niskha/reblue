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
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <functional>
#include <mutex>
#include <set>
#include <string>
#include <string_view>
#include <thread>
#include <unordered_map>
#include <vector>

#include "platform/block_fetch.h"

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

// What to do with a response: use it, ask again (a network error, 408, 429, 5xx), or give up.
enum class FetchVerdict { kOk, kRetry, kFail };

struct FetchCheck {
  FetchVerdict verdict = FetchVerdict::kFail;
  const char* reason = "";
};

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

// One background thread running the jobs posted to it, in order. With an idle callback, the thread
// also calls it every idle_period while no job is waiting (a periodic report). The thread runs for
// the life of the program: the browser build makes a few at mount and never ends them; a test may
// end one by destroying it, which finishes the jobs already posted first.
class TaskThread {
 public:
  explicit TaskThread(std::function<void()> on_idle = nullptr,
                      std::chrono::milliseconds idle_period = std::chrono::milliseconds(0));
  ~TaskThread();
  TaskThread(const TaskThread&) = delete;
  TaskThread& operator=(const TaskThread&) = delete;

  void Post(std::function<void()> job);

 private:
  void Run();

  std::function<void()> on_idle_;
  const std::chrono::milliseconds idle_period_;
  std::mutex mutex_;
  std::condition_variable wake_;
  std::deque<std::function<void()>> jobs_;
  bool stopping_ = false;
  std::thread thread_;  // last: started once the members above exist
};

// A block run fetched before its file's block list arrived (the first read of a file asks for the
// list and its first run at the same time, web_files.cpp): fetch serves those bytes the first time
// exactly that run is asked for, and fetches as usual otherwise. The bytes are checked against the
// list like any fetched run (ReadThroughBlocks), so fetching early trusts nothing more.
BlockRunFetchFn ServeEarlyRun(BlockRun run, std::vector<uint8_t> bytes, BlockRunFetchFn fetch);

// How often a file's bad blocks may be asked for again past the browser's cache (a bad copy it kept as
// immutable, or a fault on the way). Each block (its hash block's index; the block list has kListKey)
// may be asked again kPerKey times: once for a passing fault, once more for a bad copy the browser
// kept. Past that a block is the server's fault, and asking without end (a game may retry a failed
// read forever) would help nothing. At most kMaxKeys blocks of a file are tracked; past that, no more
// are asked again. Thread-safe. (Budgeting per file instead let 3 bad blocks of a movie, among dozens,
// use it up: the 4th froze the cutscene.)
//
// A key the server sent wrong kConfirmations times, asked past the cache each time (ConfirmBad), is
// known bad for the rest of the session: its reads fail at once, without a request. Otherwise a game
// retrying a read the server can't serve made a request each time (67 a second, measured: a file whose
// block list was always wrong). A single bad answer a refetch recovers counts nothing, so passing
// faults still recover.
class ReloadBudget {
 public:
  static constexpr unsigned kPerKey = 2;
  static constexpr unsigned kConfirmations = 2;
  static constexpr size_t kMaxKeys = 1024;
  static constexpr uint64_t kListKey = UINT64_MAX;

  // Whether key may be asked for again now; counts the ask when it may.
  bool Take(uint64_t key);
  // The server sent key wrong though asked past the cache. True when that made key known bad (once).
  bool ConfirmBad(uint64_t key);
  // Whether key, or any key in [first, last], is known bad.
  bool KnownBad(uint64_t key);
  bool AnyKnownBad(uint64_t first, uint64_t last);

 private:
  std::mutex mutex_;
  std::unordered_map<uint64_t, unsigned> taken_;
  std::unordered_map<uint64_t, unsigned> confirmed_;
  std::set<uint64_t> bad_;
};

// Read-ahead unit of a stream at path (a manifest path, "movie/ev001.sfd"). Cutscene movies run at
// up to about 2.2 MiB/s and their player buffers about 11 MiB before it starts: 4 MiB blocks are
// fetched as one request each (a run of 4 block URLs) and last about 2 s, against 0.5 s for a
// 1 MiB block, which a distant player's round trip can exceed. Streamed music runs far slower and
// keeps the 1 MiB block, holding less of the heap.
inline constexpr size_t kStreamBlockBytes = size_t{1} << 20;
inline constexpr size_t kMovieStreamBlockBytes = size_t{4} << 20;
static_assert(kMovieStreamBlockBytes % kFetchBlockBytes == 0 && kMovieStreamBlockBytes / kFetchBlockBytes <= kMaxRunBlocks);
size_t StreamBlockBytes(std::string_view path);

// How long streams' readers waited for data: in all, how many waits were long enough to show
// (kStreamStallUs, a few frames: playback froze), and the longest. A stream's first block (opening
// it) counts in the total only: a cutscene that starts late is not one that freezes. waiting is how
// many readers are waiting right now (the page's loading bar samples it).
inline constexpr uint64_t kStreamStallUs = 50000;
struct StreamWaitStats {
  std::atomic<uint64_t> wait_us{0};
  std::atomic<uint64_t> stalls{0};
  std::atomic<uint64_t> longest_us{0};
  std::atomic<int> waiting{0};

  void Add(uint64_t waited_us, bool opening = false);
};

// The read-ahead window of a stream (a movie, streamed music: read front to back, too large to
// keep). Reads are served from the block being read; the next block is asked for (queue) as soon
// as one is read from, and fetched elsewhere (RunPrefetch), so a reader keeping pace with playback
// never waits on the network. A read elsewhere (a seek), or one whose read-ahead failed, fetches
// its block itself. Only two blocks are held. Thread-safe; the browser build runs the fetches on
// a prefetch thread, one for movies and one for other streams (web_files.cpp).
class StreamWindow {
 public:
  // Fills out with bytes [offset, offset + length) of the stream, false on failure.
  using FetchRangeFn = std::function<bool(uint64_t offset, size_t length, uint8_t* out)>;
  // Asks for RunPrefetch(index) to be called, on another thread or later.
  using QueuePrefetchFn = std::function<void(uint64_t index)>;

  StreamWindow(uint64_t size, size_t block_bytes, FetchRangeFn fetch, QueuePrefetchFn queue,
               StreamWaitStats* stats = nullptr);

  // Up to len bytes from offset into buf: the count, 0 at or past the end, -EIO if nothing could be
  // fetched. stats, if given, gains each wait for a block.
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
  StreamWaitStats* stats_;
  std::mutex mutex_;
  std::condition_variable ready_;
  Block current_;
  Block next_;  // next_.index set while its fetch is asked for, in flight or done
  bool next_pending_ = false;
  bool next_failed_ = false;
};

#if defined(__EMSCRIPTEN__)
// Mounts base_url's files, as base_url/manifest.txt lists them, at mount_point. Sizes come from the
// manifest, which must give every file's root; a read is made by synchronous requests for 1 MiB
// block URLs on the calling thread, which must not be the page's main thread (synchronous requests
// are allowed on workers only). A file's first read fetches its block list and its first blocks at
// once. Files under stream_prefixes ("movie/") are streams: read ahead a block at a time in the
// background (StreamBlockBytes), and never kept.
bool MountGameFiles(const char* mount_point, const char* base_url, std::vector<std::string> stream_prefixes);

// For the page's loading bars (exported to it as Module._bd_web_files_waiting and
// Module._bd_web_files_bytes): how many game reads are waiting for the network right now, and the
// bytes of game data received so far.
int GameReadsWaiting();
double GameBytesReceived();

// The game data's traffic so far, for the page's frame rate counter (Module._bd_web_files_traffic)
// and the log. Any thread: every count is an atomic of its own.
struct GameFileTraffic {
  uint64_t requests = 0;
  double bytes = 0;
  int waiting = 0;         // reads waiting for the network now
  double waited_s = 0;     // time reads waited, streams included
  uint64_t stalls = 0;     // stream stalls (StreamWaitStats)
  double longest_stall_ms = 0;
  uint64_t bad_blocks = 0;
};
GameFileTraffic GameTraffic();

// Prints the requests made, bytes received, time reads waited and streams' stalls so far. The
// backend prints it every 30 s while the counts change, so a stall shows in the log and in reports.
void ReportGameFileTraffic();
#endif

}  // namespace bd::platform
