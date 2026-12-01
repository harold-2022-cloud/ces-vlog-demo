#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace simulator {

struct H264AccessUnit {
  std::vector<std::uint8_t> bytes;
  bool key_frame{false};
};

class H264FileSource {
 public:
  explicit H264FileSource(const std::string &path);

  const H264AccessUnit &next();
  std::size_t access_unit_count() const { return access_units_.size(); }
  std::size_t key_frame_count() const { return key_frame_count_; }
  std::size_t byte_count() const { return byte_count_; }

 private:
  std::vector<H264AccessUnit> access_units_;
  std::size_t key_frame_count_{0};
  std::size_t byte_count_{0};
  std::size_t cursor_{0};
};

class PcmFileSource {
 public:
  explicit PcmFileSource(const std::string &path);

  std::vector<std::uint8_t> next_frame(std::size_t bytes_per_frame);
  std::size_t byte_count() const { return bytes_.size(); }
  std::size_t loop_count() const { return loop_count_; }

 private:
  std::vector<std::uint8_t> bytes_;
  std::size_t cursor_{0};
  std::size_t loop_count_{0};
};

}  // namespace simulator
