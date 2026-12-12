#pragma once

#include <span>
#include <string_view>

namespace noctalia::ipc {

  // Both entry points pass only the command and its arguments. They share
  // the command schema, quoting, request encoding and IPC transport.
  int runCli(std::string_view invocation, std::span<char* const> args);

} // namespace noctalia::ipc
