#include "cheats/sync/zip_archive.hpp"

#include "cheats/runtime.h"

#include <onion/fs.h>
#include <onion/log.h>
#include <onion/tree.h>

#include <miniz.h>

#include <atomic>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <fcntl.h>
#include <mutex>
#include <set>
#include <string>
#include <sys/stat.h>
#include <thread>
#include <unistd.h>
#include <unordered_set>
#include <vector>

namespace onion::cheats::sync {
namespace {

constexpr size_t kMaxEntries = 50000;
constexpr mz_uint64 kMaxCheatFileBytes = 8ull * 1024ull * 1024ull;
constexpr mz_uint64 kMaxExtractedBytes = 128ull * 1024ull * 1024ull;

struct SelectedEntry {
  mz_uint index = 0;
  mz_uint64 size = 0;
  std::string relative;
};

bool safe_relative_path(const std::string &path) {
  if (path.empty() || path.size() >= 768 || path.front() == '/' ||
      path.find('\\') != std::string::npos) {
    return false;
  }
  size_t start = 0;
  while (start < path.size()) {
    const size_t slash = path.find('/', start);
    const size_t end = slash == std::string::npos ? path.size() : slash;
    const std::string part = path.substr(start, end - start);
    if (part.empty() || part == "." || part == "..") {
      return false;
    }
    if (slash == std::string::npos) {
      break;
    }
    start = slash + 1;
  }
  return true;
}

bool selected_relative_path(std::string *out, const char *name,
                            const char *const *roots, size_t root_count) {
  if (!out || !name || !name[0] || !roots || root_count == 0) {
    return false;
  }
  const std::string entry(name);
  for (size_t i = 0; i < root_count; ++i) {
    if (!roots[i] || !roots[i][0]) {
      continue;
    }
    std::string marker = roots[i];
    while (!marker.empty() && marker.back() == '/') {
      marker.pop_back();
    }
    marker += '/';

    size_t begin = std::string::npos;
    if (entry.rfind(marker, 0) == 0) {
      begin = 0;
    } else {
      const std::string nested = '/' + marker;
      const size_t found = entry.find(nested);
      if (found != std::string::npos) {
        begin = found + 1;
      }
    }
    if (begin == std::string::npos) {
      continue;
    }
    std::string relative = entry.substr(begin);
    if (!safe_relative_path(relative)) {
      return false;
    }
    const size_t slash = relative.find_last_of('/');
    const char *base = relative.c_str() +
                       (slash == std::string::npos ? 0 : slash + 1);
    if (onion_cheat_extension_rank(base, nullptr) < 0) {
      return false;
    }
    *out = std::move(relative);
    return true;
  }
  return false;
}

bool is_symlink(const mz_zip_archive_file_stat &stat) {
  const mode_t mode = static_cast<mode_t>(stat.m_external_attr >> 16);
  return (mode & S_IFMT) == S_IFLNK;
}

std::string parent_path(const std::string &path) {
  const size_t slash = path.find_last_of('/');
  return slash == std::string::npos ? std::string() : path.substr(0, slash);
}

bool write_all_fd(int fd, const void *buf, size_t len) {
  const auto *p = static_cast<const unsigned char *>(buf);
  size_t off = 0;
  while (off < len) {
    const ssize_t n = ::write(fd, p + off, len - off);
    if (n < 0) {
      if (errno == EINTR)
        continue;
      return false;
    }
    if (n == 0)
      return false;
    off += static_cast<size_t>(n);
  }
  return true;
}

} // namespace

SyncStatus extract_cheat_zip(const char *zip_path, const char *dest_root,
                             const char *const *roots, size_t root_count,
                             SyncProgressFn progress, void *progress_user,
                             SyncCancelFn should_cancel, void *cancel_user) {
  if (!zip_path || !zip_path[0] || !dest_root || !dest_root[0] || !roots ||
      root_count == 0) {
    return SyncStatus::Rejected;
  }

  mz_zip_archive zip {};
  if (!mz_zip_reader_init_file(&zip, zip_path, 0)) {
    LOG_ERROR("cheat zip open failed path=%s err=%s", zip_path,
              mz_zip_get_error_string(mz_zip_get_last_error(&zip)));
    return SyncStatus::Protocol;
  }

  SyncStatus result = SyncStatus::Protocol;
  const mz_uint count = mz_zip_reader_get_num_files(&zip);
  if (count == 0 || count > kMaxEntries) {
    LOG_ERROR("cheat zip entry count rejected count=%u", count);
    mz_zip_reader_end(&zip);
    return SyncStatus::Protocol;
  }

  std::vector<SelectedEntry> selected;
  std::set<std::string> paths;
  mz_uint64 total = 0;
  for (mz_uint i = 0; i < count; ++i) {
    if (should_cancel && should_cancel(cancel_user)) {
      result = SyncStatus::Cancelled;
      goto done;
    }
    mz_zip_archive_file_stat stat {};
    if (!mz_zip_reader_file_stat(&zip, i, &stat)) {
      goto done;
    }
    if (stat.m_is_directory) {
      continue;
    }
    std::string relative;
    if (!selected_relative_path(&relative, stat.m_filename, roots, root_count)) {
      continue;
    }
    if (!stat.m_is_supported || stat.m_is_encrypted || is_symlink(stat) ||
        stat.m_uncomp_size > kMaxCheatFileBytes ||
        total > kMaxExtractedBytes - stat.m_uncomp_size ||
        !paths.insert(relative).second) {
      LOG_ERROR("cheat zip entry rejected name=%s size=%llu", stat.m_filename,
                static_cast<unsigned long long>(stat.m_uncomp_size));
      goto done;
    }
    total += stat.m_uncomp_size;
    selected.push_back(SelectedEntry{i, stat.m_uncomp_size, std::move(relative)});
  }
  if (selected.empty() || !mkdir_tree(dest_root)) {
    result = selected.empty() ? SyncStatus::Protocol : SyncStatus::Io;
    goto done;
  }

  {
    std::unordered_set<std::string> created_dirs;
    for (const SelectedEntry &entry : selected) {
      const std::string dir = parent_path(std::string(dest_root) + '/' + entry.relative);
      if (!dir.empty() && created_dirs.insert(dir).second) {
        if (!mkdir_tree(dir.c_str())) {
          LOG_ERROR("cheat zip mkdir failed path=%s", dir.c_str());
          result = SyncStatus::Io;
          goto done;
        }
      }
    }
  }

  if (progress) {
    progress("extract", 0, static_cast<size_t>(total), progress_user);
  }
  {
    std::atomic<size_t> next_idx{0};
    std::atomic<mz_uint64> completed{0};
    std::atomic<size_t> done_files{0};
    std::atomic<int> err_status{0}; /* 0=Ok, 1=Cancelled, 2=Io */
    std::mutex progress_mu;

    auto extract_loop = [&](mz_zip_archive *archive) {
      for (;;) {
        if (err_status.load(std::memory_order_acquire) != 0)
          return;
        if (should_cancel && should_cancel(cancel_user)) {
          int expected = 0;
          err_status.compare_exchange_strong(expected, 1,
                                             std::memory_order_acq_rel);
          return;
        }
        const size_t idx = next_idx.fetch_add(1, std::memory_order_relaxed);
        if (idx >= selected.size())
          return;

        const SelectedEntry &entry = selected[idx];
        const std::string dest = std::string(dest_root) + '/' + entry.relative;
        size_t out_size = 0;
        void *buf = mz_zip_reader_extract_to_heap(archive, entry.index,
                                                  &out_size, 0);
        if (!buf) {
          LOG_ERROR("cheat zip extract failed path=%s err=%s", dest.c_str(),
                    mz_zip_get_error_string(mz_zip_get_last_error(archive)));
          int expected = 0;
          err_status.compare_exchange_strong(expected, 2,
                                             std::memory_order_acq_rel);
          return;
        }
        const int fd = ::open(dest.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0666);
        const bool wrote =
            (fd >= 0) && write_all_fd(fd, buf, out_size) && (::close(fd) == 0);
        if (fd >= 0 && !wrote) {
          ::close(fd);
        }
        mz_free(buf);
        if (!wrote) {
          (void)::unlink(dest.c_str());
          LOG_ERROR("cheat zip write failed path=%s errno=%d", dest.c_str(),
                    errno);
          int expected = 0;
          err_status.compare_exchange_strong(expected, 2,
                                             std::memory_order_acq_rel);
          return;
        }
        const mz_uint64 comp =
            completed.fetch_add(entry.size, std::memory_order_relaxed) +
            entry.size;
        const size_t n = done_files.fetch_add(1, std::memory_order_relaxed) + 1;
        if (progress && ((n & 63u) == 0 || n == selected.size())) {
          std::lock_guard<std::mutex> lock(progress_mu);
          progress("extract", static_cast<size_t>(comp),
                   static_cast<size_t>(total), progress_user);
        }
      }
    };

    const size_t worker_count = selected.size() >= 64 ? 3 : 0;
    std::vector<std::thread> workers;
    workers.reserve(worker_count);
    for (size_t w = 0; w < worker_count; ++w) {
      workers.emplace_back([&]() {
        mz_zip_archive wzip{};
        if (mz_zip_reader_init_file(&wzip, zip_path, 0)) {
          extract_loop(&wzip);
          mz_zip_reader_end(&wzip);
        }
      });
    }
    extract_loop(&zip);
    for (std::thread &t : workers) {
      t.join();
    }

    const int st = err_status.load(std::memory_order_acquire);
    if (st == 1) {
      result = SyncStatus::Cancelled;
      goto done;
    }
    if (st == 2) {
      result = SyncStatus::Io;
      goto done;
    }
  }
  LOG_DEBUG("cheat zip extracted files=%zu bytes=%llu", selected.size(),
            static_cast<unsigned long long>(total));
  result = SyncStatus::Ok;

done:
  mz_zip_reader_end(&zip);
  return result;
}

} // namespace onion::cheats::sync
