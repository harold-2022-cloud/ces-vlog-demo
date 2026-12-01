#pragma once

#include <fstream>
#include <initializer_list>
#include <mutex>
#include <string>
#include <utility>

namespace simulator {

class JsonlLogger {
 public:
  explicit JsonlLogger(const std::string &path);

  void event(const std::string &name,
             std::initializer_list<std::pair<std::string, std::string>> fields = {});

 private:
  static std::string escape(const std::string &value);
  std::ofstream output_;
  std::mutex mutex_;
};

}  // namespace simulator
