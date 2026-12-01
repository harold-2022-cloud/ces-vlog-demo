#include "simulator/file_media_source.h"

#include <algorithm>
#include <fstream>
#include <iterator>
#include <stdexcept>

namespace simulator {
namespace {

std::vector<std::uint8_t> read_file(const std::string &path) {
  std::ifstream input(path, std::ios::binary);
  if (!input) throw std::runtime_error("cannot open media file: " + path);
  std::vector<std::uint8_t> bytes((std::istreambuf_iterator<char>(input)), {});
  if (bytes.empty()) throw std::runtime_error("media file is empty: " + path);
  return bytes;
}

struct NalUnit {
  std::size_t begin;
  std::size_t end;
  std::size_t payload;
  int type;
};

std::size_t start_code_size(const std::vector<std::uint8_t> &bytes, std::size_t at) {
  if (at + 3 <= bytes.size() && bytes[at] == 0 && bytes[at + 1] == 0 &&
      bytes[at + 2] == 1) {
    return 3;
  }
  if (at + 4 <= bytes.size() && bytes[at] == 0 && bytes[at + 1] == 0 &&
      bytes[at + 2] == 0 && bytes[at + 3] == 1) {
    return 4;
  }
  return 0;
}

std::vector<NalUnit> scan_nals(const std::vector<std::uint8_t> &bytes) {
  std::vector<std::pair<std::size_t, std::size_t>> starts;
  for (std::size_t i = 0; i + 3 <= bytes.size();) {
    const std::size_t length = start_code_size(bytes, i);
    if (length != 0) {
      starts.emplace_back(i, length);
      i += length;
    } else {
      ++i;
    }
  }
  if (starts.empty()) throw std::runtime_error("H.264 file is not Annex-B (no start codes)");

  std::vector<NalUnit> nals;
  for (std::size_t i = 0; i < starts.size(); ++i) {
    const std::size_t begin = starts[i].first;
    const std::size_t payload = begin + starts[i].second;
    const std::size_t end = i + 1 < starts.size() ? starts[i + 1].first : bytes.size();
    if (payload < end) nals.push_back({begin, end, payload, bytes[payload] & 0x1f});
  }
  return nals;
}

}  // namespace

H264FileSource::H264FileSource(const std::string &path) {
  const auto file = read_file(path);
  byte_count_ = file.size();
  const auto nals = scan_nals(file);
  const bool has_aud = std::any_of(nals.begin(), nals.end(),
                                   [](const NalUnit &nal) { return nal.type == 9; });
  if (!has_aud) {
    throw std::runtime_error(
        "H.264 fixture has no AUD NAL units; run scripts/prepare_fixtures.sh");
  }

  H264AccessUnit current;
  bool has_vcl = false;
  auto finish = [&]() {
    if (!has_vcl || current.bytes.empty()) return;
    if (current.key_frame) ++key_frame_count_;
    access_units_.push_back(std::move(current));
    current = H264AccessUnit{};
    has_vcl = false;
  };

  for (const auto &nal : nals) {
    if (nal.type == 9 && has_vcl) finish();
    current.bytes.insert(current.bytes.end(), file.begin() + nal.begin,
                         file.begin() + nal.end);
    if (nal.type == 1 || nal.type == 5) has_vcl = true;
    if (nal.type == 5) current.key_frame = true;
  }
  finish();

  if (access_units_.empty()) throw std::runtime_error("H.264 fixture contains no video access units");
  if (key_frame_count_ == 0) throw std::runtime_error("H.264 fixture contains no IDR key frame");
}

const H264AccessUnit &H264FileSource::next() {
  const auto &unit = access_units_[cursor_];
  cursor_ = (cursor_ + 1) % access_units_.size();
  return unit;
}

PcmFileSource::PcmFileSource(const std::string &path) : bytes_(read_file(path)) {
  if (bytes_.size() < 640) {
    throw std::runtime_error("PCM fixture must contain at least one 20 ms frame (640 bytes)");
  }
  if (bytes_.size() % 2 != 0) throw std::runtime_error("PCM fixture has an odd byte count");
}

std::vector<std::uint8_t> PcmFileSource::next_frame(std::size_t bytes_per_frame) {
  std::vector<std::uint8_t> frame(bytes_per_frame);
  for (std::size_t i = 0; i < bytes_per_frame; ++i) {
    frame[i] = bytes_[cursor_++];
    if (cursor_ == bytes_.size()) {
      cursor_ = 0;
      ++loop_count_;
    }
  }
  return frame;
}

}  // namespace simulator
