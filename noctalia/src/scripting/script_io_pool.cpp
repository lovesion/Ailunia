#include "scripting/script_io_pool.h"

#include <algorithm>
#include <utility>

namespace scripting {

  ScriptIoPool& ScriptIoPool::instance() {
    static ScriptIoPool pool;
    return pool;
  }

  ScriptIoPool::ScriptIoPool(std::size_t workerCount)
      : m_queue("ail-script-io", std::clamp<std::size_t>(workerCount, 1, 4), DemandQueue::Shutdown::CancelPending, kMaxQueuedTasks) {}

  bool ScriptIoPool::post(std::function<void()> task) {
    return m_queue.post(std::move(task));
  }

} // namespace scripting
