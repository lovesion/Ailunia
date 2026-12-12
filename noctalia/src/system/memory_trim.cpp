#include "system/memory_trim.h"

#include "core/log.h"

#ifdef NOCTALIA_HAVE_ZUI
#include "ailunia_zui.h"
#endif

#include <algorithm>
#include <cctype>
#include <cinttypes>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <limits>
#include <fcntl.h>
#include <fstream>
#include <iterator>
#include <link.h>
#include <malloc.h>
#include <string>
#include <string_view>
#include <sys/mman.h>
#include <unistd.h>
#include <vector>

#ifdef NOCTALIA_USE_JEMALLOC
#include <jemalloc/jemalloc.h>

// MALLCTL_ARENAS_ALL is the number -1, so it must be stringified before it can
// be concatenated into a mallctl name.
#define MEMORY_TRIM_STRINGIFY_HELPER(x) #x
#define MEMORY_TRIM_STRINGIFY(x) MEMORY_TRIM_STRINGIFY_HELPER(x)
#define MEMORY_TRIM_PURGE_NAME "arena." MEMORY_TRIM_STRINGIFY(MALLCTL_ARENAS_ALL) ".purge"
#endif

namespace {

  constexpr Logger kLog("memory");

  // /proc/self/pagemap: bit 63 = present, bit 61 = file-backed. A copy-on-write
  // page is anonymous, so bit 61 is clear for it.
  constexpr std::uint64_t kPresentBit = 1ULL << 63;
  constexpr std::uint64_t kFileBackedBit = 1ULL << 61;

  std::size_t pageSize() {
    static const std::size_t value = static_cast<std::size_t>(::sysconf(_SC_PAGESIZE));
    return value > 0 ? value : 4096;
  }

  struct Mapping {
    std::uintptr_t start = 0;
    std::uintptr_t end = 0;
    std::uintptr_t offset = 0;
    std::uint64_t rssKiB = 0;
    std::uint64_t anonymousKiB = UINT64_MAX;
    std::uint64_t swapKiB = UINT64_MAX;
    std::uint64_t lockedKiB = UINT64_MAX;
    bool executable = false;
    bool fileData = false;
    bool heap = false;
  };

  bool endsWith(std::string_view text, std::string_view suffix) {
    return text.size() >= suffix.size() && text.substr(text.size() - suffix.size()) == suffix;
  }

  // Paths that must never be trimmed: devices, anonymous memfds, replaced files.
  bool isSkippedPath(std::string_view path) {
    return path.substr(0, 5) == "/dev/" || path.substr(0, 7) == "/memfd:" || endsWith(path, "(deleted)");
  }

  bool isFontFile(std::string_view path) {
    return endsWith(path, ".ttf") || endsWith(path, ".ttc") || endsWith(path, ".otf");
  }

  // A /proc/self/smaps header line starts with a hex address range.
  bool isHeaderLine(const std::string& line) {
    const std::size_t dash = line.find('-');
    return dash > 0 && dash < 24 && std::isxdigit(static_cast<unsigned char>(line[0])) != 0;
  }

  // Parse one /proc/self/smaps header line ("start-end perms offset dev inode path").
  bool parseHeader(const std::string& line, Mapping& out) {
    const std::size_t dash = line.find('-');
    if (dash == std::string::npos || dash < 2) {
      return false;
    }
    const std::size_t space = line.find(' ', dash);
    if (space == std::string::npos || space + 5 > line.size()) {
      return false;
    }
    std::uintptr_t start = 0;
    std::uintptr_t end = 0;
    if (std::sscanf(line.substr(0, dash).c_str(), "%lx", &start) != 1
        || std::sscanf(line.substr(dash + 1, space - dash - 1).c_str(), "%lx", &end) != 1) {
      return false;
    }
    const std::string_view perms(line.data() + space + 1, 4);
    if (perms.size() != 4) {
      return false;
    }

    // Everything after the fifth field on the header line is the path.
    std::string_view rest(line);
    std::size_t pathStart = space + 1;
    for (int field = 0; field < 4; ++field) {
      const std::size_t next = rest.find(' ', pathStart);
      if (next == std::string_view::npos) {
        pathStart = std::string_view::npos;
        break;
      }
      pathStart = rest.find_first_not_of(' ', next);
    }
    const std::string_view path =
        pathStart == std::string_view::npos ? std::string_view{} : rest.substr(std::min(pathStart, rest.size()));

    const bool fileBacked = !path.empty() && path.front() == '/' && !isSkippedPath(path);
    out = Mapping{};
    out.start = start;
    out.end = end;
#if defined(NOCTALIA_HAVE_ZUI) && defined(__GLIBC__) && !defined(NOCTALIA_USE_JEMALLOC) && defined(MADV_NOHUGEPAGE)
    if (perms == "rw-p" && path == "[heap]") {
      out.heap = true;
      return true;
    }
#endif
    out.executable = perms == "r-xp";
    const bool fontCache = perms == "r--s" && path.contains("/fontconfig/") && path.contains(".cache-");
    out.fileData = fontCache || (perms == "r--p" && isFontFile(path));
#if defined(AILUNIA_CPU_RENDERER) && defined(__GLIBC__)
    // glibc may map a separate collation table for a locale. One lookup
    // during startup can leave a whole file-backed huge page resident.
    // Keep the locale and mapping intact. As with fonts, only clean file
    // pages qualify below. Do not extend this to the shared locale archive.
    if (perms == "r--p" && endsWith(path, "/LC_COLLATE")) out.fileData = true;
#endif
    return fileBacked && (out.executable || perms == "r--p" || fontCache)
        && std::sscanf(line.c_str() + space + 5, "%lx", &out.offset) == 1;
  }

  std::uint64_t parseKiB(const std::string& line) {
    const auto colon = line.find(':');
    std::uint64_t value = 0;
    if (colon == std::string::npos || std::sscanf(line.c_str() + colon + 1, "%" SCNu64, &value) != 1) {
      return UINT64_MAX;
    }
    return value;
  }

  // Release the clean file pages of one mapping. Pages that are not present or
  // not file-backed (copy-on-write) stay.
  std::uint64_t trimMapping(int pagemap, const Mapping& mapping) {
    const std::size_t page = pageSize();
    if ((mapping.end - mapping.start) / page > (std::size_t{1} << 20)) {
      return 0; // >4 GiB mapping: not something a shell should hold
    }
    std::uint64_t released = 0;
    std::uint64_t entries[512] = {};
    std::uintptr_t at = mapping.start;
    while (at < mapping.end) {
      const std::size_t count = std::min<std::size_t>(std::size(entries), (mapping.end - at) / page);
      if (count == 0) {
        break;
      }
      const off_t offset = static_cast<off_t>((at / page) * sizeof(std::uint64_t));
      const ssize_t got = ::pread(pagemap, entries, count * sizeof(std::uint64_t), offset);
      if (got != static_cast<ssize_t>(count * sizeof(std::uint64_t))) {
        return released;
      }
      std::size_t run = 0;
      for (std::size_t i = 0; i < count; ++i) {
        const bool cleanFilePage = (entries[i] & kPresentBit) != 0 && (entries[i] & kFileBackedBit) != 0;
        if (cleanFilePage) {
          ++run;
          if (i + 1 < count) {
            continue;
          }
        }
        const std::size_t last = cleanFilePage ? i + 1 : i;
        if (run > 0) {
          const std::uintptr_t from = at + (last - run) * page;
          if (::madvise(reinterpret_cast<void*>(from), run * page, MADV_DONTNEED) == 0) {
            released += static_cast<std::uint64_t>(run) * page / 1024;
          }
        }
        run = 0;
      }
      at += count * page;
    }
    return released;
  }

  struct Reclaim {
    int pagemap;
    memory_trim::Result& result;
    std::vector<Mapping> readOnly;
    std::vector<Mapping> segments;

    void release(const Mapping& mapping) {
      const auto released = trimMapping(pagemap, mapping);
      if (released != 0) {
        ++result.mappings;
        result.releasedKiB += released;
      }
    }
  };

  // A read-only VMA alone is insufficient: a loader may have relocated
  // writable data before protecting it (RELRO). Only intersect full file
  // pages of permanently read-only load segments, while the object is loaded.
  int trimReadOnlySegments(dl_phdr_info* info, std::size_t, void* context) {
    auto& reclaim = *static_cast<Reclaim*>(context);
    const auto page = pageSize();
    reclaim.segments.clear();
    for (std::size_t i = 0; i < info->dlpi_phnum; ++i) {
      const auto& ph = info->dlpi_phdr[i];
      if (ph.p_type != PT_LOAD || ph.p_flags != PF_R || ph.p_filesz < page) continue;

      const auto base = info->dlpi_addr + ph.p_vaddr;
      const auto begin = (base + page - 1) / page * page;
      const auto end = (base + ph.p_filesz) / page * page;
      if (begin >= end) continue;
      // smaps is ordered by address. A segment may be split into several VMAs.
      auto it = std::ranges::lower_bound(reclaim.readOnly, begin, {}, &Mapping::end);
      for (; it != reclaim.readOnly.end() && it->start < end; ++it) {
        Mapping range = *it;
        range.start = std::max(range.start, begin);
        range.end = std::min(range.end, end);
        if (range.start >= range.end) continue;
        if (it->offset + (range.start - it->start) != ph.p_offset + (range.start - base)) continue;
        reclaim.segments.push_back(range);
      }
    }
    // The program headers themselves usually live in the first PT_LOAD.
    // Do not fault them (and potentially a whole 2 MiB folio) back in by
    // walking the rest of the headers after releasing that first segment.
    for (const auto& range : reclaim.segments) reclaim.release(range);
    return 0;
  }

} // namespace

namespace memory_trim {

  void purgeAllocator() {
#ifdef NOCTALIA_USE_JEMALLOC
    // jemalloc exports no malloc_trim; purge unused pages in every arena.
    const int error = mallctl(MEMORY_TRIM_PURGE_NAME, nullptr, nullptr, nullptr, 0);
    if (error != 0) {
      kLog.debug("jemalloc arena purge failed: {}", std::strerror(error));
    }
#elif defined(__GLIBC__)
    malloc_trim(0);
#endif
  }

  Result trimFilePages() {
    Result result;
    std::ifstream smaps("/proc/self/smaps");
    if (!smaps) {
      return result;
    }

    const int pagemap = ::open("/proc/self/pagemap", O_RDONLY | O_CLOEXEC);
    Reclaim reclaim{pagemap, result, {}, {}};
    std::string line;
    Mapping mapping;
    bool inMapping = false;

    const auto flush = [&] {
      if (!inMapping) {
        return;
      }
      inMapping = false;
      if (mapping.heap) {
#ifdef MADV_NOHUGEPAGE
        // On THP=always, khugepaged can fault the holes punched by malloc_trim
        // back into a 2 MiB page. Change only the glibc heap policy, never
        // discard its contents or change the policy inherited across exec.
        if (mapping.lockedKiB == 0 && line.starts_with("VmFlags:") && !line.contains(" nh")) {
          (void)::madvise(reinterpret_cast<void*>(mapping.start), mapping.end - mapping.start, MADV_NOHUGEPAGE);
        }
#endif
        return;
      }
      // Any anonymous or swapped page means the mapping holds private data that
      // madvise would reset to the file contents; leave the whole mapping alone.
      if (mapping.anonymousKiB != 0 || mapping.swapKiB != 0 || mapping.lockedKiB != 0
          || mapping.rssKiB == UINT64_MAX) {
        return;
      }
      // The ELF loader walk below can fault in previously cold headers.
      if (mapping.rssKiB == 0 && (mapping.offset != 0 || mapping.executable || mapping.fileData || pagemap < 0)) return;
      if (pagemap < 0) {
        // Without pagemap the per-page distinction is unavailable. Executable
        // pages are still safe to drop; read-only data is not.
        if (mapping.executable
            && ::madvise(reinterpret_cast<void*>(mapping.start), mapping.end - mapping.start, MADV_DONTNEED) == 0) {
          ++result.mappings;
          result.releasedKiB += mapping.rssKiB;
        }
        return;
      }
      if (mapping.executable || mapping.fileData) {
        reclaim.release(mapping);
      } else {
        reclaim.readOnly.push_back(mapping);
      }
    };

    while (std::getline(smaps, line)) {
      if (isHeaderLine(line)) {
        flush();
        inMapping = parseHeader(line, mapping);
        continue;
      }
      if (!inMapping) {
        continue;
      }
      if (line.starts_with("Rss:")) {
        mapping.rssKiB = parseKiB(line);
      } else if (line.starts_with("Anonymous:")) {
        mapping.anonymousKiB = parseKiB(line);
      } else if (line.starts_with("Swap:")) {
        mapping.swapKiB = parseKiB(line);
      } else if (line.starts_with("Locked:")) {
        mapping.lockedKiB = parseKiB(line);
      } else if (line.starts_with("VmFlags:")) {
        flush();
      }
    }
    flush();
    if (pagemap >= 0) {
      if (!reclaim.readOnly.empty()) ::dl_iterate_phdr(trimReadOnlySegments, &reclaim);
      ::close(pagemap);
    }
    return result;
  }

  int Schedule::nextWakeMs(Clock::time_point now) const {
    const auto due = deadline();
    if (now >= due) {
      return 0;
    }
    const auto remaining = std::chrono::ceil<std::chrono::milliseconds>(due - now).count();
    return static_cast<int>(std::min<std::int64_t>(remaining, std::numeric_limits<int>::max()));
  }

  void Schedule::maybeRun(Clock::time_point now) {
    if (now < deadline()) {
#ifdef NOCTALIA_HAVE_ZUI
      if (now >= m_nextGraphics) {
        m_nextGraphics = now + kGraphicsInterval;
        ailunia_zui_trim_idle();
      }
#endif
      return;
    }
    const auto started = Clock::now();
    m_periodic = now + kMaxInterval;
    m_quiet = Clock::time_point::max();
#ifdef NOCTALIA_HAVE_ZUI
    m_nextGraphics = now + kGraphicsInterval;
    ailunia_zui_trim_idle();
#endif
    purgeAllocator();
    const Result released = trimFilePages();
    if (released.releasedKiB > 0) {
      const auto elapsed = Clock::now() - started;
#ifdef AILUNIA_CPU_RENDERER
      // Keep the same debug output without bringing the general-purpose
      // formatting machinery back into memory at the end of every trim.
      char message[144];
      const auto micros = std::chrono::duration_cast<std::chrono::microseconds>(elapsed).count();
      std::snprintf(message, sizeof(message), "reclaim: %" PRIu32 " mappings, %" PRIu64 " KiB returned in %lld us",
                    released.mappings, released.releasedKiB, static_cast<long long>(micros));
      detail::logMessage(LogLevel::Debug, "memory", message);
#else
      kLog.debug("reclaim: {} mappings, {} KiB returned in {} us", released.mappings, released.releasedKiB,
                 std::chrono::duration_cast<std::chrono::microseconds>(elapsed).count());
#endif
    }
  }

} // namespace memory_trim
