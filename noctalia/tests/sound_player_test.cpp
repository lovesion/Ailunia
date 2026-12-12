#include "core/deferred_call.h"
#include "pipewire/sound_player.h"
#include "tests/test_check.h"

#include <array>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <poll.h>
#include <sndfile.h>

namespace {
  int attempts = 0;

  void waitForDecode() {
    pollfd fd{.fd = DeferredCall::wakeFd(), .events = POLLIN};
    TEST_CHECK(::poll(&fd, 1, 2000) == 1);
  }

  void dispatchDecode() {
    waitForDecode();
    DeferredCall::drainWakeFd();
    for (auto& fn : DeferredCall::takePending()) fn();
  }
}

// No audio server is needed. Record attempted playback, including retries
// after the server was unavailable, without sending audio to a device.
extern "C" pw_thread_loop* __wrap_pw_thread_loop_new(const char*, const spa_dict*) {
  ++attempts;
  return nullptr;
}

int main() {
  namespace fs = std::filesystem;
  char dir[] = "/tmp/ailunia-sound-XXXXXX";
  TEST_CHECK(::mkdtemp(dir) != nullptr);
  const fs::path root(dir);
  const auto theme = root / "sounds" / "test";
  fs::create_directories(theme / "stereo");
  std::ofstream(theme / "index.theme") << "[Sound Theme]\nName=Test\nDirectories=stereo\n";
  const auto sample = theme / "stereo" / "audio-volume-change.wav";
  SF_INFO info{};
  info.samplerate = 48000;
  info.channels = 1;
  info.format = SF_FORMAT_WAV | SF_FORMAT_PCM_16;
  auto* file = sf_open(sample.c_str(), SFM_WRITE, &info);
  TEST_CHECK(file);
  const std::array<short, 4> wave{0, 2000, -2000, 0};
  TEST_CHECK(sf_write_short(file, wave.data(), 4) == 4);
  TEST_CHECK(sf_close(file) == 0);
  TEST_CHECK(::setenv("XDG_DATA_HOME", dir, 1) == 0 && ::setenv("XDG_DATA_DIRS", dir, 1) == 0);
  const auto event = SoundPlayer::kEventVolumeChange;
  {
    SoundPlayer player;
    player.setTheme("test");
    player.setEventEnabled(event, false);
    player.play(event);
    player.setEventEnabled(event, true);
    player.setVolume(0);
    player.play(event);
    TEST_CHECK(attempts == 0);
    player.setVolume(1);
    player.play(event);
    player.play(event);
    waitForDecode(); // Result is queued, but its main-thread callback hasn't run yet.
    player.setTheme("");
    dispatchDecode();
    TEST_CHECK(attempts == 0);
    player.setTheme("test");
    player.play(event);
    player.play(event);
    dispatchDecode();
    TEST_CHECK(attempts == 1);
    TEST_CHECK(!player.loadPluginSound(7, "ping", sample));
    fs::remove(sample);
    player.play(event); // cache hit
    TEST_CHECK(attempts == 2);
    player.setShellSoundsEnabled(false);
    player.play(event);
    player.playPluginSound(7, "ping");
    TEST_CHECK(attempts == 3);
  }
  fs::remove_all(root);
}
