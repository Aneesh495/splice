#include "expand/pattern.hpp"
#include <iostream>

int main(int argc, char** argv) {
  if ((argc - 1) % 2 != 0) return 2;
  for (int i = 1; i < argc; i += 2) {
    std::cout << (splice_shell::expand::pattern_match(argv[i], argv[i + 1], true) ? "1\n" : "0\n");
  }
  return 0;
}
