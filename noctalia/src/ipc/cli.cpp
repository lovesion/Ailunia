#include "ipc/cli.h"

#include "cli/help.h"
#include "cli/schema_msg.h"
#include "ipc/ipc_client.h"
#include "util/string_utils.h"

#include <cstdio>
#include <nlohmann/json.hpp>
#include <print>
#include <string>
#include <string_view>

namespace noctalia::ipc {

  int runCli(std::string_view invocation, std::span<char* const> args) {
    if (args.empty()) {
      std::println(stderr, "error: msg requires a command (try: {} --help)", invocation);
      return 1;
    }

    const std::string_view command = args.front();
    if (command == "--help" || command == "-h") {
      std::print("{}", cli::renderHelp(cli::kMsgCmd, invocation));
      return 0;
    }
    if (args.size() >= 2 && (std::string_view(args.back()) == "--help" || std::string_view(args.back()) == "-h")) {
      if (const cli::Command* spec = cli::findMsgCommand(command); spec != nullptr) {
        std::string path(invocation);
        path += ' ';
        path.append(command);
        std::print("{}", cli::renderHelp(*spec, path));
        return 0;
      }
    }

    if (command == "notification-show" && args.size() >= 3) {
      std::string body(args[2]);
      for (const char* word : args.subspan(3)) {
        body += ' ';
        body += word;
      }
      const nlohmann::json payload = {{"summary", std::string(args[1])}, {"body", std::move(body)}};
      return IpcClient::send(std::string(command) + " " + payload.dump());
    }

    // Commands with flags are re-split by the shell-word parser, so arguments that would not
    // survive whitespace splitting are quoted; plain tokens go out unchanged.
    const cli::Command* spec = cli::findMsgCommand(command);
    const bool quoteArgs = spec != nullptr && !spec->flags.empty();
    std::string cmd(command);
    for (const std::string_view arg : args.subspan(1)) {
      cmd += ' ';
      if (quoteArgs && (arg.empty() || arg.find_first_of(" \t\n\r'\"\\") != std::string_view::npos)) {
        cmd += StringUtils::shellQuote(arg);
      } else {
        cmd += arg;
      }
    }
    return IpcClient::send(cmd);
  }

} // namespace noctalia::ipc
