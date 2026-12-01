#include "simulator/jsonl_logger.h"

#include <chrono>
#include <iomanip>
#include <iostream>
#include <sstream>
#include <stdexcept>

namespace simulator {

JsonlLogger::JsonlLogger(const std::string &path)
    : output_(path, std::ios::out | std::ios::app) {
  if (!output_) {
    throw std::runtime_error("cannot open JSONL log: " + path);
  }
}

std::string JsonlLogger::escape(const std::string &value) {
  std::ostringstream escaped;
  for (const unsigned char c : value) {
    switch (c) {
      case '\\': escaped << "\\\\"; break;
      case '"': escaped << "\\\""; break;
      case '\n': escaped << "\\n"; break;
      case '\r': escaped << "\\r"; break;
      case '\t': escaped << "\\t"; break;
      default:
        if (c < 0x20) {
          escaped << "\\u" << std::hex << std::setw(4) << std::setfill('0')
                  << static_cast<int>(c) << std::dec;
        } else {
          escaped << c;
        }
    }
  }
  return escaped.str();
}

void JsonlLogger::event(
    const std::string &name,
    std::initializer_list<std::pair<std::string, std::string>> fields) {
  const auto now = std::chrono::system_clock::now();
  const auto epoch_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                            now.time_since_epoch())
                            .count();
  std::ostringstream line;
  line << "{\"ts_ms\":" << epoch_ms << ",\"event\":\"" << escape(name) << '"';
  for (const auto &field : fields) {
    line << ",\"" << escape(field.first) << "\":\"" << escape(field.second) << '"';
  }
  line << '}';

  std::lock_guard<std::mutex> lock(mutex_);
  output_ << line.str() << '\n';
  output_.flush();
  std::cout << line.str() << std::endl;
}

}  // namespace simulator
