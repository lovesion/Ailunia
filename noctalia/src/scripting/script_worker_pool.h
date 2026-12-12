#pragma once

#include "core/demand_queue.h"

#include <cstddef>
#include <functional>

namespace scripting {

  class ScriptWorkerPool {
  public:
    static ScriptWorkerPool& instance();

    ScriptWorkerPool(const ScriptWorkerPool&) = delete;
    ScriptWorkerPool& operator=(const ScriptWorkerPool&) = delete;

    [[nodiscard]] bool post(std::function<void()> task);

  private:
    friend class ::DemandQueueTestAccess;
    explicit ScriptWorkerPool(std::size_t workerCount = 4);
    DemandQueue m_queue;
  };

} // namespace scripting
