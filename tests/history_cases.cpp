#include "history/history.hpp"
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <stdexcept>
using splice_shell::history::Store;
void check(bool condition) {
  if (!condition) throw std::runtime_error("history retention invariant failed");
}
int main(int argc, char** argv) {
  if (argc != 2) return 2;
  const std::string path = argv[1];
  std::filesystem::remove(path);
  {
    Store store(path, 2);
    check(store.append({"one", 1, 0, "/"}));
    check(store.append({"two", 2, 0, "/"}));
    check(store.append({"three", 3, 0, "/"}));
    auto entries = store.entries();
    check(entries.size() == 2 && entries.front().command == "two");
    check(store.search("one").empty());
  }
  {
    Store store(path, 2);
    check(store.open());
    check(store.entries().size() == 2 && store.entries().back().command == "three");
    std::ifstream disk(path);
    std::string data((std::istreambuf_iterator<char>(disk)), {});
    check(data.find("one") == std::string::npos);
  }
  {
    Store store(path, 0);
    check(store.append({"discard", 4, 0, "/"}));
    check(store.entries().empty());
    check(std::filesystem::file_size(path) == 0);
  }
  std::filesystem::remove(path);
  std::cout << "history retention: 3 cases passed\n";
}
