#include "core/demand_queue.h"

#include <algorithm>
#include <pthread.h>
#include <system_error>
#include <utility>

DemandQueue::DemandQueue(std::string name, std::size_t parallelism, Shutdown shutdown, std::size_t maxQueued,
                         std::chrono::milliseconds idle)
    : m_name(std::move(name)), m_shutdown(shutdown), m_maxQueued(maxQueued), m_idle(idle),
      m_slots(std::max<std::size_t>(1, parallelism)) {}

DemandQueue::~DemandQueue() { stop(); }

std::jthread DemandQueue::startWorker(DemandQueue& queue, Slot& slot) {
  return std::jthread([&queue, &slot] { queue.run(slot); });
}

std::size_t DemandQueue::workerCount() const {
  std::scoped_lock lock(m_mutex);
  return m_live;
}

bool DemandQueue::post(Task task, StartFailure failure) {
  if (!task) return false;
  std::jthread retired;
  {
    std::scoped_lock lock(m_mutex);
    if (m_stopping || m_tasks.size() >= m_maxQueued) return false;

    // Count workers still starting as available. Reserving the slot and
    // timing out both happen under this lock: neither can strand a new job.
    if (m_tasks.size() >= m_live - m_busy && m_live < m_slots.size()) {
      auto& slot = *std::ranges::find(m_slots, false, &Slot::live);
      try {
        auto worker = m_startWorker(*this, slot);
        retired = std::move(slot.thread);
        slot.thread = std::move(worker);
        slot.live = true;
        ++m_live;
      } catch (const std::system_error&) {
        // A live worker will take the job once free. With none, the caller
        // must see the failure before we accept work that cannot run.
        if (m_live == 0) {
          if (failure == StartFailure::Reject) return false;
          throw;
        }
      }
    }
    m_tasks.push_back(std::move(task));
  }
  m_work.notify_one();
  if (retired.joinable()) retired.join();
  return true;
}

void DemandQueue::run(Slot& slot) {
  pthread_setname_np(pthread_self(), m_name.c_str());
  std::unique_lock lock(m_mutex);
  for (;;) {
    m_work.wait_for(lock, m_idle, [this] { return m_stopping || !m_tasks.empty(); });
    if (m_tasks.empty()) {
      slot.live = false;
      --m_live;
      return;
    }
    ++m_busy;
    Task task = std::move(m_tasks.front());
    m_tasks.pop_front();
    lock.unlock();
    task();
    task = {}; // Captures can enqueue more work when released.
    lock.lock();
    --m_busy;
  }
}

void DemandQueue::stop() {
  std::deque<Task> discarded;
  {
    std::scoped_lock lock(m_mutex);
    if (m_stopping) return;
    m_stopping = true;
    if (m_shutdown == Shutdown::CancelPending) discarded.swap(m_tasks);
  }
  m_work.notify_all();
  for (auto& slot : m_slots) {
    if (slot.thread.joinable()) slot.thread.join();
  }
}
