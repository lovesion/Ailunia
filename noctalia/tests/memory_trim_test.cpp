#include "system/memory_trim.h"
#include "tests/test_check.h"

#include <clocale>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <sys/mman.h>
#include <unistd.h>

namespace {
  // Keep the probe away from the headers and string literals used by the test.
  struct alignas(65536) Probe {
    unsigned char padding[256 * 1024];
    unsigned char marker;
    unsigned char trailing[256 * 1024 - 1];
  };
  constexpr Probe kReadOnlyData{.marker = 42};
  constexpr std::uint64_t kPresent = 1ULL << 63;

  std::uint64_t pageEntry(int fd, const void* pointer, long pageSize) {
    std::uint64_t entry = 0;
    const auto index = reinterpret_cast<std::uintptr_t>(pointer) / pageSize;
    TEST_CHECK(::pread(fd, &entry, sizeof(entry), static_cast<off_t>(index * sizeof(entry))) == sizeof(entry));
    return entry;
  }

#if defined(AILUNIA_CPU_RENDERER) && defined(__GLIBC__)
  void checkCollation(int pagemap, long page) {
    char dir[] = "/tmp/ailunia-collation-XXXXXX";
    TEST_CHECK(::mkdtemp(dir) != nullptr);
    const int parent = ::open(dir, O_DIRECTORY | O_RDONLY | O_CLOEXEC);
    TEST_CHECK(parent >= 0);
    const int file = ::openat(parent, "LC_COLLATE", O_CREAT | O_EXCL | O_RDWR | O_CLOEXEC, 0600);
    TEST_CHECK(file >= 0 && ::ftruncate(file, page) == 0);
    const unsigned char marker = 37;
    TEST_CHECK(::pwrite(file, &marker, 1, 0) == 1);
    auto* clean = static_cast<unsigned char*>(::mmap(nullptr, page, PROT_READ, MAP_PRIVATE, file, 0));
    auto* copy = static_cast<unsigned char*>(::mmap(nullptr, page, PROT_READ | PROT_WRITE, MAP_PRIVATE, file, 0));
    TEST_CHECK(clean != MAP_FAILED && copy != MAP_FAILED);
    ::close(file);
    copy[0] = 93;
    TEST_CHECK(::mprotect(copy, page, PROT_READ) == 0);
    TEST_CHECK(*static_cast<volatile unsigned char*>(clean) == marker);
    if (pagemap >= 0) TEST_CHECK(pageEntry(pagemap, clean, page) & kPresent);

    // Also exercise the active locale. The guest fixture supplies zh_CN.
    const char* locale = std::setlocale(LC_COLLATE, "");
    if (!locale) locale = std::setlocale(LC_COLLATE, "C");
    TEST_CHECK(locale);
    const int before = std::strcoll("中文", "阿里");
    TEST_CHECK(before != 0);
    memory_trim::trimFilePages();
    if (pagemap >= 0) {
      TEST_CHECK(!(pageEntry(pagemap, clean, page) & kPresent));
      TEST_CHECK(pageEntry(pagemap, copy, page) & kPresent);
    }
    TEST_CHECK(*static_cast<volatile unsigned char*>(clean) == marker);
    TEST_CHECK(*static_cast<volatile unsigned char*>(copy) == 93);
    TEST_CHECK(std::strcoll("中文", "阿里") == before);
    std::printf("LC_COLLATE %s, consistent before and after reclaim\n", locale);
    TEST_CHECK(::munmap(clean, page) == 0 && ::munmap(copy, page) == 0);
    TEST_CHECK(::unlinkat(parent, "LC_COLLATE", 0) == 0);
    ::close(parent);
    TEST_CHECK(::rmdir(dir) == 0);
  }
#endif
}

int main() {
  const long page = ::sysconf(_SC_PAGESIZE);
  TEST_CHECK(page > 0);
  const int fd = ::open("/proc/self/pagemap", O_RDONLY | O_CLOEXEC);
#if defined(AILUNIA_CPU_RENDERER) && defined(__GLIBC__)
  checkCollation(fd, page);
#endif
  const auto* probe = &kReadOnlyData.marker;
  const auto* value = static_cast<const volatile unsigned char*>(probe);
  TEST_CHECK(*value == 42);
  if (fd >= 0) TEST_CHECK(pageEntry(fd, probe, page) & kPresent);

  // An unrelated private mapping can also appear as r--p, including after a write.
  const int file = ::open("/proc/self/exe", O_RDONLY | O_CLOEXEC);
  TEST_CHECK(file >= 0);
  auto* data = static_cast<unsigned char*>(
      ::mmap(nullptr, page * 3, PROT_READ | PROT_WRITE, MAP_PRIVATE, file, 0)
  );
  TEST_CHECK(data != MAP_FAILED);
  ::close(file);
  data[page * 2] = 99;
  TEST_CHECK(::mprotect(data, page * 3, PROT_READ) == 0);
  TEST_CHECK(::mprotect(data + page, page, PROT_NONE) == 0);
  TEST_CHECK(*static_cast<volatile unsigned char*>(data) == 0x7f);
  using namespace std::chrono_literals;
  const auto now = memory_trim::Clock::now();
  memory_trim::Schedule schedule(now);
  TEST_CHECK(schedule.nextWakeMs(now) == 5000);
  schedule.maybeRun(now + 4999ms);
  TEST_CHECK(schedule.nextWakeMs(now + 4999ms) == 1);
  TEST_CHECK(schedule.nextWakeMs(now + 5s) == 0);
  schedule.maybeRun(now + 5s);
  TEST_CHECK(schedule.deadline() == now + 35s);
  schedule.rendered(now + 6s);
  TEST_CHECK(schedule.deadline() == now + 10s);
  schedule.rendered(now + 7s);
  TEST_CHECK(schedule.deadline() == now + 11s);
  if (fd >= 0) TEST_CHECK(!(pageEntry(fd, probe, page) & kPresent));
  TEST_CHECK(*value == 42);
  // A loop turn at the graphics deadline can release finished surfaces.
  // It must not evict code, change the next wake or defer the full sweep.
  TEST_CHECK(schedule.nextWakeMs(now + 9s) == 2000);
  schedule.maybeRun(now + 10s);
  TEST_CHECK(schedule.deadline() == now + 11s);
  if (fd >= 0) TEST_CHECK(pageEntry(fd, probe, page) & kPresent);
  schedule.rendered(now + 34s);
  TEST_CHECK(schedule.deadline() == now + 35s);
  schedule.maybeRun(now + 35s);
  TEST_CHECK(schedule.deadline() == now + 65s);
  if (fd >= 0) {
    TEST_CHECK(!(pageEntry(fd, probe, page) & kPresent));
    TEST_CHECK(pageEntry(fd, data, page) & kPresent);
    ::close(fd);
  }
  TEST_CHECK(*value == 42 && data[page * 2] == 99);
  TEST_CHECK(::munmap(data, page * 3) == 0);
}
