#include "ipc/cli.h"

#include <clocale>
#include <cstddef>

int main(int argc, char* argv[]) {
  std::setlocale(LC_ALL, "");
  std::setlocale(LC_NUMERIC, "C");
  if (argc == 0) return 1;
  return noctalia::ipc::runCli("ailuniactl", {argv + 1, static_cast<std::size_t>(argc - 1)});
}
