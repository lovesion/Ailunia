#include "core/deferred_call.h"
#include "core/demand_queue.h"
#include "scripting/luau_host.h"
#include "scripting/plugin_state_store.h"
#include "scripting/script_api_context.h"
#include "scripting/script_runtime.h"
#include "scripting/script_worker_pool.h"
#include "tests/test_check.h"

#include <atomic>
#include <chrono>
#include <semaphore>
#include <system_error>
#include <thread>

using namespace std::chrono_literals;

// Fail only this queue's worker creation, without changing process limits.
class DemandQueueTestAccess {
public:
  static DemandQueue& scripts() { return scripting::ScriptWorkerPool::instance().m_queue; }

  static void failStarts(DemandQueue& queue, bool fail) {
    std::scoped_lock lock(queue.m_mutex);
    queue.m_startWorker = fail ? &unavailable : &DemandQueue::startWorker;
  }

private:
  static std::jthread unavailable(DemandQueue&, DemandQueue::Slot&) {
    throw std::system_error(std::make_error_code(std::errc::resource_unavailable_try_again));
  }
};

int main() {
  DemandQueue queue("test-demand", 2, DemandQueue::Shutdown::Drain, 1, 25ms);
  TEST_CHECK(queue.workerCount() == 0);
  TEST_CHECK(!queue.post({}));
  std::counting_semaphore<2> started(0), resume(0);
  std::binary_semaphore done(0);
  auto blocked = [&] {
    started.release();
    resume.acquire();
  };

  for (int i = 0; i < 2; ++i) {
    TEST_CHECK(queue.post(blocked));
    TEST_CHECK(started.try_acquire_for(2s));
  }
  TEST_CHECK(queue.workerCount() == 2);
  TEST_CHECK(queue.post([&] { done.release(); }));
  TEST_CHECK(!queue.post([] {}));
  resume.release(2);
  TEST_CHECK(done.try_acquire_for(2s));
  const auto deadline = std::chrono::steady_clock::now() + 2s;
  while (queue.workerCount() && std::chrono::steady_clock::now() < deadline) {
    std::this_thread::sleep_for(2ms);
  }
  TEST_CHECK(queue.workerCount() == 0);
  TEST_CHECK(queue.post([&] {
    TEST_CHECK(queue.post([&] { done.release(); }));
  }));
  TEST_CHECK(done.try_acquire_for(2s));
  queue.stop();
  TEST_CHECK(queue.workerCount() == 0 && !queue.post([] {}));

  // Failing to expand a busy pool must preserve the job and its thread affinity.
  {
    DemandQueue limited("test-limited", 2);
    TEST_CHECK(limited.post(blocked));
    TEST_CHECK(started.try_acquire_for(2s));
    DemandQueueTestAccess::failStarts(limited, true);
    const auto caller = std::this_thread::get_id();
    TEST_CHECK(limited.post([&] {
      TEST_CHECK(std::this_thread::get_id() != caller);
      done.release();
    }));
    TEST_CHECK(limited.workerCount() == 1);
    resume.release();
    TEST_CHECK(done.try_acquire_for(2s));
  }

  // A task in progress must finish in both cases. Only the script event
  // queue must also drain its pending tasks.
  for (const auto mode : {DemandQueue::Shutdown::Drain, DemandQueue::Shutdown::CancelPending}) {
    DemandQueue serial("test-shutdown", 1, mode);
    std::atomic<int> completed = 0;
    TEST_CHECK(serial.post([&] {
      blocked();
      ++completed;
    }));
    TEST_CHECK(started.try_acquire_for(2s));
    TEST_CHECK(serial.post([&] { ++completed; }));
    std::thread stop([&] { serial.stop(); });
    const auto stopDeadline = std::chrono::steady_clock::now() + 2s;
    while (serial.post([] {})) {
      TEST_CHECK(std::chrono::steady_clock::now() < stopDeadline);
      std::this_thread::sleep_for(1ms);
    }
    resume.release();
    stop.join();
    TEST_CHECK(completed == (mode == DemandQueue::Shutdown::Drain ? 2 : 1));
  }

  // Exercise the real runtime. A failed initial post and its failed retry
  // keep the load pending without spinning or executing Luau inline.
  auto& scripts = DemandQueueTestAccess::scripts();
  scripting::ScriptApiContext api;
  scripting::ScriptRuntime runtime("test/demand:service", {}, api, {});
  auto& state = scripting::PluginStateStore::instance();
  DemandQueueTestAccess::failStarts(scripts, true);
  runtime.start("=demand",
                "noctalia.state.set('loaded', true)\n"
                "function ping() noctalia.state.set('ping', true) end\n"
                "function onExit() noctalia.state.set('exit', true) end\n", {});
  for (auto& fn : DeferredCall::takePending()) fn();
  TEST_CHECK(DeferredCall::takePending().empty());
  TEST_CHECK(!state.get("test/demand", "loaded"));
  TEST_CHECK(runtime.enqueueCall("ping", {}));
  DemandQueueTestAccess::failStarts(scripts, false);
  for (auto& fn : DeferredCall::takePending()) fn();
  const auto idleDeadline = std::chrono::steady_clock::now() + 6s;
  while (scripts.workerCount() && std::chrono::steady_clock::now() < idleDeadline) {
    std::this_thread::sleep_for(5ms);
  }
  TEST_CHECK(!scripts.workerCount() && state.get("test/demand", "ping") == "true");

  // An event-driven service accepts a timer tick without restarting the pool.
  for (auto& fn : DeferredCall::takePending()) fn();
  TEST_CHECK(runtime.loadedWithoutUpdate());
  TEST_CHECK(runtime.enqueueUpdate({}));
  TEST_CHECK(!scripts.workerCount() && DeferredCall::takePending().empty());

  // If a real callback and its retry fail to start a worker, even a no-op
  // tick must give the pending callback another chance to run.
  DemandQueueTestAccess::failStarts(scripts, true);
  TEST_CHECK(runtime.enqueueCall("ping", {}));
  for (auto& fn : DeferredCall::takePending()) fn();
  TEST_CHECK(!runtime.loadedWithoutUpdate() && DeferredCall::takePending().empty());
  TEST_CHECK(runtime.enqueueUpdate({}));
  auto retry = DeferredCall::takePending();
  TEST_CHECK(retry.size() == 1);

  // Stop before the deferred retry runs. No worker can run onExit.
  std::thread stop([&] {
    runtime.stop();
    done.release();
  });
  TEST_CHECK(done.try_acquire_for(2s));
  stop.join();
  DemandQueueTestAccess::failStarts(scripts, false);
  for (auto& fn : retry) fn();
  for (auto& fn : DeferredCall::takePending()) fn();
  TEST_CHECK(!state.get("test/demand", "exit") && LuauHost::memorySnapshot().empty());
  TEST_CHECK(!scripts.workerCount() && !runtime.enqueueUpdate({}));
}
