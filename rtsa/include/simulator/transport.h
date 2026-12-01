#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>

#include "simulator/jsonl_logger.h"

namespace simulator {

struct TransportConfig {
  std::string app_id;
  std::string token;
  std::string channel;
  std::string uid;
  std::string rtm_token;
  std::string rtm_uid;
  std::string rtm_channel;
  std::string sdk_log_path;
  std::string received_pcm_path;
  int width{1920};
  int height{1080};
  int fps{30};
  bool enable_rtm{true};
};

class MediaTransport {
 public:
  virtual ~MediaTransport() = default;
  virtual const char *name() const = 0;
  virtual void start() = 0;
  virtual bool send_h264(const std::uint8_t *data, std::size_t size,
                         bool key_frame, std::int64_t timestamp_ms) = 0;
  virtual bool send_pcm16(const std::uint8_t *data, std::size_t size,
                          std::int64_t timestamp_ms) = 0;
  virtual std::uint64_t received_audio_bytes() const = 0;
  virtual bool rtm_ready() const = 0;
  virtual bool publish_rtm(const std::string &message) = 0;
  virtual void stop() = 0;
};

std::unique_ptr<MediaTransport> create_media_transport(
    const TransportConfig &config, JsonlLogger &logger);

}  // namespace simulator
