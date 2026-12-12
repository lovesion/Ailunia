#include "render/render_target.h"
#include "shell/bar/widget.h"
#include "tests/test_check.h"

#include <memory>

namespace {

  class Counter final : public Widget {
  public:
    void create() override { setRoot(std::make_unique<Node>()); }
    bool wantsSecondTicks() const override { return clock; }
    bool expandsInLane() const noexcept override { return expands; }
    using Widget::requestUpdate;

    bool clock = false;
    bool expands = false;
    bool reschedule = false;
    int updates = 0;
    int layouts = 0;

  private:
    void doUpdate(Renderer&) override {
      ++updates;
      if (reschedule) requestUpdate();
    }
    void doLayout(Renderer&, float, float) override {
      ++layouts;
      root()->setSize(12.0F, 8.0F);
    }
  };

} // namespace

int main() {
  using Pass = Widget::FramePass;
  RenderTarget target;
  Counter fixed, ticker, spacer;
  ticker.clock = true;
  spacer.expands = true;
  for (auto* item : {&fixed, &ticker, &spacer}) item->create();
  auto frame = [&](Pass pass) {
    for (auto* item : {&fixed, &ticker, &spacer}) item->prepareFrame(target.renderer(), 720, 34, pass);
  };
  frame(Pass::All);
  TEST_CHECK(fixed.updates == 1 && fixed.layouts == 1);
  spacer.root()->setSize(180, 8);
  for (auto* item : {&fixed, &ticker, &spacer}) item->onSecondTick();
  ticker.requestUpdate();
  frame(Pass::Requested);
  TEST_CHECK(ticker.updates == 2 && ticker.layouts == 2);
  TEST_CHECK(fixed.updates == 1 && fixed.layouts == 1);
  TEST_CHECK(spacer.updates == 1 && spacer.layouts == 2 && spacer.width() == 12.0F);

  // Layout alone never consumes an update. A full refresh includes it once.
  fixed.requestUpdate();
  frame(Pass::LayoutOnly);
  TEST_CHECK(fixed.updates == 1 && fixed.layouts == 2);
  frame(Pass::All);
  frame(Pass::Requested);
  TEST_CHECK(fixed.updates == 2 && fixed.layouts == 3);
  TEST_CHECK(ticker.updates == 3 && ticker.layouts == 4);

  // Changes originating in the current pass survive for the next frame.
  fixed.reschedule = true;
  fixed.requestUpdate();
  frame(Pass::Requested);
  fixed.reschedule = false;
  frame(Pass::Requested);
  TEST_CHECK(fixed.updates == 4 && fixed.layouts == 5);
  TEST_CHECK(ticker.updates == 3 && ticker.layouts == 4);
}
