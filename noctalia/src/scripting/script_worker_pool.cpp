#include "scripting/script_worker_pool.h"

#include <algorithm>
#include <utility>

namespace scripting {

  ScriptWorkerPool& ScriptWorkerPool::instance() {
    static ScriptWorkerPool pool;
    return pool;
  }

  ScriptWorkerPool::ScriptWorkerPool(std::size_t workerCount)
      : m_queue("ail-script", std::clamp<std::size_t>(workerCount, 1, 8), DemandQueue::Shutdown::Drain) {}

  bool ScriptWorkerPool::post(std::function<void()> task) {
    return m_queue.post(std::move(task), DemandQueue::StartFailure::Reject);
  }

} // namespace scripting
