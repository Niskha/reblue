/**
 * @file    platform/web_files.cpp
 * @brief   Game files in a browser: a WASMFS backend mounted at a directory that reads each file on
 *          demand with HTTP range requests.
 *
 * @license   BSD 3-Clause License
 *            See LICENSE file in the project root for full license text.
 */
//
// Emscripten's own fetch backend learns a file's size from the network, and the SDK stats every
// file under the game folder when it mounts it, so that backend downloaded most of the disc before
// the game read anything. Here sizes come from a manifest served beside the files (manifest.txt:
// "<size> <path>" per line), and a read is one synchronous range request on the calling thread:
// game threads are workers, where synchronous requests are allowed, so nothing waits on the page's
// main thread and no proxy thread is needed. The manifest and every response are untrusted: paths
// are validated, URLs percent-encoded, and a response must hold exactly the bytes asked for.
#include "platform/web_files.h"

#include <charconv>
#include <cstring>
#include <unordered_set>

#if defined(__EMSCRIPTEN__)
#include <emscripten/fetch.h>
#include <emscripten/threading.h>
#include <emscripten/wasmfs.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <emscripten/emscripten.h>

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <condition_variable>
#include <cstdio>
#include <deque>
#include <memory>
#include <mutex>
#include <thread>
#include <unordered_map>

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
constexpr uint64_t kMaxFileBytes = uint64_t{1} << 40;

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
      error = "expected \"<size> <path>\"" + where;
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
    const std::string_view path = line.substr(space + 1);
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
    entries.push_back({std::string(path), size});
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

#if defined(__EMSCRIPTEN__)

namespace {

using wasmfs::backend_t;
using wasmfs::oflags_t;

std::atomic<uint64_t> g_requests{0};
std::atomic<uint64_t> g_bytes{0};
// Time game threads spent waiting for data in read(): for streams and for other files.
std::atomic<uint64_t> g_stream_wait_us{0};
std::atomic<uint64_t> g_file_wait_us{0};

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

// GETs url on this thread: the whole of it into whole when length is 0, else bytes
// [offset, offset + length) into out. A ranged response must be 206 with exactly length bytes; a
// server that ignores Range (200) sends the whole file, and the range is taken from it.
bool FetchSync(const std::string& url, uint64_t offset, size_t length, std::vector<uint8_t>& whole,
               uint8_t* out) {
  emscripten_fetch_attr_t attr;
  emscripten_fetch_attr_init(&attr);
  std::strcpy(attr.requestMethod, "GET");
  attr.attributes = EMSCRIPTEN_FETCH_LOAD_TO_MEMORY | EMSCRIPTEN_FETCH_SYNCHRONOUS;
  std::string range;
  const char* headers[] = {"Range", nullptr, nullptr};
  if (length > 0) {
    range = "bytes=" + std::to_string(offset) + "-" + std::to_string(offset + length - 1);
    headers[1] = range.c_str();
    attr.requestHeaders = headers;
  }
  emscripten_fetch_t* fetch = emscripten_fetch(&attr, url.c_str());
  if (fetch == nullptr) {
    return false;
  }
  bool ok = false;
  const uint64_t got = fetch->numBytes;
  if (length == 0 && fetch->status == 200) {
    whole.assign(fetch->data, fetch->data + got);
    ok = true;
  } else if (length > 0 && fetch->status == 206 && got == length) {
    std::memcpy(out, fetch->data, length);
    ok = true;
  } else if (length > 0 && fetch->status == 200 && got >= offset + length) {
    std::memcpy(out, fetch->data + offset, length);
    ok = true;
  }
  if (!ok) {
    std::fprintf(stderr, "web files: GET %s (%s) failed: status %u, %llu bytes\n", url.c_str(),
                 range.empty() ? "whole" : range.c_str(), fetch->status, static_cast<unsigned long long>(got));
  }
  g_requests.fetch_add(1, std::memory_order_relaxed);
  g_bytes.fetch_add(got, std::memory_order_relaxed);
  emscripten_fetch_close(fetch);
  return ok;
}

// A read-only file whose bytes are fetched on each read.
class RangeFile : public wasmfs::DataFile {
 public:
  RangeFile(mode_t mode, backend_t backend, std::string url, uint64_t size)
      : DataFile(mode, backend), url_(std::move(url)), size_(size) {}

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
    std::vector<uint8_t> unused;
    WaitTimer timer(g_file_wait_us);
    return FetchSync(url_, static_cast<uint64_t>(offset), len, unused, buf) ? static_cast<ssize_t>(len) : -EIO;
  }
  ssize_t write(const uint8_t*, size_t, off_t) override { return -EROFS; }
  int setSize(off_t) override { return -EROFS; }
  int flush() override { return 0; }
  off_t getSize() override { return static_cast<off_t>(size_); }

  std::string url_;
  uint64_t size_;
};

// A stream (a movie, streamed music): read front to back while it plays, and far too large to keep.
// Reads are served from a window of two aligned blocks: the one being read, and the next, which a
// background thread fetches while the current one is consumed. Nothing is kept past the window,
// and a stream is never cached. A read elsewhere (a seek) fetches its block on the calling thread.
struct StreamState {
  struct Block {
    uint64_t index = UINT64_MAX;
    std::vector<uint8_t> data;
  };

  std::string url;
  uint64_t size = 0;
  std::mutex mutex;
  std::condition_variable ready;
  Block current;
  Block next;            // next.index set while its fetch is in flight or done
  bool next_pending = false;
  bool next_failed = false;

  uint64_t BlockCount() const { return (size + kStreamBlockBytes - 1) / kStreamBlockBytes; }
  size_t BlockLength(uint64_t index) const {
    return static_cast<size_t>(std::min<uint64_t>(kStreamBlockBytes, size - index * kStreamBlockBytes));
  }
};

bool FetchBlock(StreamState& state, uint64_t index, std::vector<uint8_t>& data) {
  data.resize(state.BlockLength(index));
  std::vector<uint8_t> unused;
  return FetchSync(state.url, index * kStreamBlockBytes, data.size(), unused, data.data());
}

// One thread fetches every stream's next block, in the order they are asked for.
class Prefetcher {
 public:
  static Prefetcher& Get() {
    static Prefetcher& prefetcher = *new Prefetcher;
    return prefetcher;
  }

  void Queue(std::shared_ptr<StreamState> state, uint64_t index) {
    {
      std::lock_guard lock(mutex_);
      jobs_.emplace_back(std::move(state), index);
    }
    wake_.notify_one();
  }

 private:
  Prefetcher() {
    std::thread([this] { Run(); }).detach();
  }

  void Run() {
    while (true) {
      std::pair<std::shared_ptr<StreamState>, uint64_t> job;
      {
        std::unique_lock lock(mutex_);
        wake_.wait(lock, [this] { return !jobs_.empty(); });
        job = std::move(jobs_.front());
        jobs_.pop_front();
      }
      StreamState& state = *job.first;
      std::vector<uint8_t> data;
      const bool ok = FetchBlock(state, job.second, data);
      {
        std::lock_guard lock(state.mutex);
        if (state.next_pending && state.next.index == job.second) {
          state.next.data = std::move(data);
          state.next_pending = false;
          state.next_failed = !ok;
        }
      }
      state.ready.notify_all();
    }
  }

  std::mutex mutex_;
  std::condition_variable wake_;
  std::deque<std::pair<std::shared_ptr<StreamState>, uint64_t>> jobs_;
};

class StreamFile : public wasmfs::DataFile {
 public:
  StreamFile(mode_t mode, backend_t backend, std::string url, uint64_t size)
      : DataFile(mode, backend), state_(std::make_shared<StreamState>()) {
    state_->url = std::move(url);
    state_->size = size;
  }

 private:
  int open(oflags_t) override { return 0; }
  int close() override { return 0; }
  ssize_t read(uint8_t* buf, size_t len, off_t offset) override {
    StreamState& state = *state_;
    if (offset < 0) {
      return -EINVAL;
    }
    if (static_cast<uint64_t>(offset) >= state.size || len == 0) {
      return 0;
    }
    len = static_cast<size_t>(std::min<uint64_t>(len, state.size - static_cast<uint64_t>(offset)));
    size_t done = 0;
    while (done < len) {
      const uint64_t position = static_cast<uint64_t>(offset) + done;
      const uint64_t index = position / kStreamBlockBytes;
      std::unique_lock lock(state.mutex);
      if (state.current.index != index) {
        WaitTimer timer(g_stream_wait_us);
        if (state.next.index == index) {
          state.ready.wait(lock, [&] { return !state.next_pending; });
        }
        if (state.next.index == index && !state.next_failed) {
          state.current = std::move(state.next);
          state.next = {};
        } else {
          // A seek, or the read-ahead failed: fetch this block here.
          state.next = {};
          state.next_pending = false;
          lock.unlock();
          StreamState::Block block{index, {}};
          const bool ok = FetchBlock(state, index, block.data);
          lock.lock();
          if (!ok) {
            return done > 0 ? static_cast<ssize_t>(done) : -EIO;
          }
          state.current = std::move(block);
        }
      }
      const size_t within = static_cast<size_t>(position - index * kStreamBlockBytes);
      const size_t count = std::min(len - done, state.current.data.size() - within);
      std::memcpy(buf + done, state.current.data.data() + within, count);
      done += count;
      // Ask for the block after this one, unless it is coming or this is the last.
      if (state.next.index != index + 1 && index + 1 < state.BlockCount()) {
        state.next = {index + 1, {}};
        state.next_pending = true;
        state.next_failed = false;
        Prefetcher::Get().Queue(state_, index + 1);
      }
    }
    return static_cast<ssize_t>(len);
  }
  ssize_t write(const uint8_t*, size_t, off_t) override { return -EROFS; }
  int setSize(off_t) override { return -EROFS; }
  int flush() override { return 0; }
  off_t getSize() override { return static_cast<off_t>(state_->size); }

  std::shared_ptr<StreamState> state_;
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
  RangeBackend(std::string base_url, std::unordered_map<std::string, uint64_t> sizes,
               std::vector<std::string> stream_prefixes)
      : base_url_(std::move(base_url)), sizes_(std::move(sizes)), stream_prefixes_(std::move(stream_prefixes)) {}

  std::shared_ptr<wasmfs::DataFile> createFile(mode_t) override { return nullptr; }
  std::shared_ptr<wasmfs::Directory> createDirectory(mode_t mode) override {
    return std::make_shared<RangeDirectory>(mode, this, "");
  }
  std::shared_ptr<wasmfs::Symlink> createSymlink(std::string) override { return nullptr; }

  // The file the manifest lists at path ("/dir/name"), or null: nothing else can be made here.
  std::shared_ptr<wasmfs::DataFile> CreateListedFile(const std::string& path, mode_t mode) {
    const auto it = sizes_.find(path);
    if (it == sizes_.end()) {
      return nullptr;
    }
    const std::string url = base_url_ + EncodeUrlPath(path);
    for (const std::string& prefix : stream_prefixes_) {
      if (path.compare(1, prefix.size(), prefix) == 0) {
        return std::make_shared<StreamFile>(mode, this, url, it->second);
      }
    }
    return std::make_shared<RangeFile>(mode, this, url, it->second);
  }

 private:
  std::string base_url_;
  std::unordered_map<std::string, uint64_t> sizes_;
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
  if (!FetchSync(base + "/manifest.txt", 0, 0, manifest_bytes, nullptr)) {
    return false;
  }
  std::vector<ManifestEntry> entries;
  std::string error;
  const std::string_view text(reinterpret_cast<const char*>(manifest_bytes.data()), manifest_bytes.size());
  if (!ParseManifest(text, entries, error) || entries.empty()) {
    std::fprintf(stderr, "web files: manifest: %s\n", error.empty() ? "no files listed" : error.c_str());
    return false;
  }
  std::unordered_map<std::string, uint64_t> sizes;
  for (const ManifestEntry& entry : entries) {
    sizes.emplace("/" + entry.path, entry.size);
  }
  wasmfs::backend_t backend = wasmfs::wasmFS.addBackend(std::make_unique<RangeBackend>(base, std::move(sizes), std::move(stream_prefixes)));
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
  std::printf("web files: %llu requests, %.1f MiB so far; reads waited %.2f s (streams %.2f s)\n",
              static_cast<unsigned long long>(g_requests.load(std::memory_order_relaxed)),
              g_bytes.load(std::memory_order_relaxed) / 1048576.0,
              (g_file_wait_us.load() + g_stream_wait_us.load()) / 1e6, g_stream_wait_us.load() / 1e6);
}

#endif

}  // namespace bd::platform
