#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>

#include "simulator/jsonl_logger.h"

namespace simulator {

// CV75 PORTING POINT: implement this observer in the platform integration
// layer. RTSA callback threads must only enqueue work; they must never block on
// the speaker, encoder control, HTTP, filesystem, or JSON parsing.
class MediaTransportObserver {
 public:
  virtual ~MediaTransportObserver() = default;

  virtual void on_convoai_pcm(std::uint32_t /*remote_uid*/,
                              const std::uint8_t * /*data*/,
                              std::size_t /*size*/, int /*sample_rate_hz*/,
                              int /*channels*/, int /*duration_ms*/) {}
  virtual void on_target_bitrate(std::uint32_t /*target_bps*/) {}
  virtual void on_key_frame_requested(std::uint32_t /*remote_uid*/) {}
  virtual void on_token_will_expire() {}
  virtual void on_rtm_message(const char * /*source_uid*/,
                              const char * /*channel*/,
                              const char * /*custom_type*/,
                              const std::uint8_t * /*data*/,
                              std::size_t /*size*/) {}
};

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
  MediaTransportObserver *observer{nullptr};
};

class MediaTransport {
 public:
  virtual ~MediaTransport() = default;
  virtual const char *name() const = 0;
  virtual void set_observer(MediaTransportObserver * /*observer*/) {}
  virtual void start() = 0;
  virtual bool send_h264(const std::uint8_t *data, std::size_t size,
                         bool key_frame, std::int64_t timestamp_ms) = 0;
  virtual bool send_pcm16(const std::uint8_t *data, std::size_t size,
                          std::int64_t timestamp_ms) = 0;
  virtual std::uint64_t received_audio_bytes() const = 0;
  virtual bool rtm_ready() const = 0;
  virtual bool publish_rtm(const std::string &message) = 0;
  // Called by a non-SDK renewal worker. Implementations must never log the
  // token value.
  virtual bool renew_token(const std::string & /*token*/) { return false; }
  virtual void stop() = 0;
};

std::unique_ptr<MediaTransport> create_media_transport(
    const TransportConfig &config, JsonlLogger &logger);

}  // namespace simulator
