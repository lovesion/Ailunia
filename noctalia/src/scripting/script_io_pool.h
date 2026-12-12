#pragma once

#include "core/demand_queue.h"

#include <cstddef>
#include <functional>

namespace scripting {

  // Dedicated to potentially blocking plugin filesystem reads so they cannot
  // occupy ScriptWorkerPool threads that drain plugin VM events.
  class ScriptIoPool {
  public:
    static ScriptIoPool& instance();

    ScriptIoPool(const ScriptIoPool&) = delete;
    ScriptIoPool& operator=(const ScriptIoPool&) = delete;

    [[nodiscard]] bool post(std::function<void()> task);

  private:
    explicit ScriptIoPool(std::size_t workerCount = 2);
    static constexpr std::size_t kMaxQueuedTasks = 64;
    DemandQueue m_queue;
  };

} // namespace scripting
