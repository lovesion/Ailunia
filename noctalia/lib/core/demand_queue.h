#pragma once

#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <deque>
#include <functional>
#include <limits>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

class DemandQueueTestAccess;

// A separate queue per workload. No worker at construction or after an idle
// interval; a burst can still use the full concurrency limit. The owner calls
// stop() before destroying any state accessed by tasks.
class DemandQueue {
public:
  enum class Shutdown { CancelPending, Drain };
  enum class StartFailure { Propagate, Reject };
  using Task = std::function<void()>;

  explicit DemandQueue(std::string name, std::size_t parallelism, Shutdown shutdown = Shutdown::CancelPending,
                       std::size_t maxQueued = std::numeric_limits<std::size_t>::max(),
                       std::chrono::milliseconds idle = std::chrono::seconds(3));
  ~DemandQueue();
  DemandQueue(const DemandQueue&) = delete;
  DemandQueue& operator=(const DemandQueue&) = delete;

  // Reject opts in to a false return when no worker can be started.
  bool post(Task task, StartFailure failure = StartFailure::Propagate);
  void stop();
  [[nodiscard]] std::size_t workerCount() const;

private:
  struct Slot {
    std::jthread thread;
    bool live = false;
  };
  friend class DemandQueueTestAccess;
  static std::jthread startWorker(DemandQueue& queue, Slot& slot);
  decltype(&startWorker) m_startWorker = &startWorker;
  void run(Slot& slot);

  const std::string m_name;
  const Shutdown m_shutdown;
  const std::size_t m_maxQueued;
  const std::chrono::milliseconds m_idle;
  mutable std::mutex m_mutex;
  std::condition_variable m_work;
  std::deque<Task> m_tasks;
  std::vector<Slot> m_slots;
  std::size_t m_busy = 0;
  std::size_t m_live = 0;
  bool m_stopping = false;
};
