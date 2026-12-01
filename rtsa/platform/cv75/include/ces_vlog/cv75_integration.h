#pragma once

#include <atomic>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

#include "simulator/transport.h"

namespace ces_vlog::cv75 {

// REST POST /device/v1/registrations/capture accepts only these values.
enum class CaptureKind { kFullBody, kPortrait };

struct H264AccessUnit {
  const std::uint8_t *data{nullptr};
  std::size_t size{0};
  bool key_frame{false};
  std::int64_t monotonic_timestamp_ms{0};
};

struct Pcm16Frame {
  const std::uint8_t *data{nullptr};
  std::size_t size{0};
  std::int64_t monotonic_timestamp_ms{0};
  int sample_rate_hz{16000};
  int channels{1};
  int duration_ms{20};
};

struct CaptureItem {
  std::string capture_id;
  CaptureKind kind{CaptureKind::kPortrait};
};

// DTO decoded by the CV75 HTTP adapter. The device-control HTTP thread calls
// Cv75Integration::request_capture() and returns HTTP 202 immediately.
struct CaptureCommand {
  std::string request_id;
  std::string registration_id;
  std::string display_name;
  std::string n1_upload_url;
  std::vector<CaptureItem> captures;
};

struct CapturedJpeg {
  std::string capture_id;
  CaptureKind kind{CaptureKind::kPortrait};
  std::vector<std::uint8_t> bytes;
  std::int64_t captured_at_ms{0};
  std::int64_t capture_monotonic_ns{0};
};

struct DeviceHealth {
  bool camera_ready{false};
  bool encoder_ready{false};
  bool microphone_ready{false};
  bool speaker_ready{false};
  bool tpu_ready{false};
  bool rtc_joined{false};
  bool rtm_ready{false};
  bool audio_uplink_enabled{false};
  std::size_t capture_queue_depth{0};
  std::size_t video_queue_depth{0};
  std::size_t audio_queue_depth{0};
  std::uint64_t video_frames_dropped{0};
  std::uint64_t audio_frames_dropped{0};
  std::uint64_t audio_frames_gated{0};
};

struct AudioUplinkStatus {
  bool enabled{false};
  std::string conversation_id;
  std::int64_t expires_at_ms{0};
};

// Snapshot returned by GET /device/v1/captures/{request_id}. The HTTP layer
// serializes this DTO; capture worker state is kept in the shared layer so the
// CV75 BSP adapter does not need a second job database.
struct CaptureJobStatus {
  std::string request_id;
  std::string registration_id;
  std::string state;
  std::string visitor_id;
  std::string error_code;
};

// CV75 PORTING POINT A: implement this interface with the Ambarella camera,
// TPU, H.264 encoder, audio input/output, and overlay APIs. The callbacks may
// arrive on vendor threads. Their buffers only need to remain valid until the
// callback returns.
class Cv75Platform {
 public:
  using H264Callback = std::function<void(const H264AccessUnit &)>;
  using PcmCallback = std::function<void(const Pcm16Frame &)>;

  virtual ~Cv75Platform() = default;
  virtual bool start(H264Callback h264_callback,
                     PcmCallback pcm_callback) = 0;
  virtual void stop() = 0;

  // Apply label to the TPU/overlay pipeline before H.264 encoding. The
  // registration ID is the lookup key; email must never be sent to CV75.
  virtual bool set_visitor_label(const std::string &registration_id,
                                 const std::string &display_name) = 0;
  virtual void clear_visitor_label(const std::string &registration_id) = 0;

  // Capture from the clean camera branch, not from the annotated H.264 output.
  virtual bool capture_jpeg(CaptureKind kind, CapturedJpeg *output) = 0;

  // These methods must enqueue work onto the corresponding hardware thread.
  virtual void enqueue_speaker_pcm(const std::uint8_t *data, std::size_t size,
                                   int sample_rate_hz, int channels,
                                   int duration_ms) = 0;
  // Drop all queued PCM, stop current playback/DMA and reset the playback
  // state. This must return quickly and is mandatory when a conversation ends.
  virtual void reset_speaker() = 0;
  virtual void enqueue_encoder_bitrate(std::uint32_t target_bps) = 0;
  virtual void enqueue_force_idr() = 0;
  virtual void enqueue_rtm_message(const std::uint8_t *data, std::size_t size,
                                   const std::string &custom_type) = 0;
  virtual DeviceHealth health() const = 0;
};

// CV75 PORTING POINT B: implement with the provisioned N1 URL and device key.
// Upload uses POST /api/v1/visitors multipart metadata + JPEGs. No browser
// deletion capability is required for the device-authenticated endpoint.
class N1VisitorClient {
 public:
  virtual ~N1VisitorClient() = default;
  virtual bool upload_captures(const CaptureCommand &command,
                               const std::vector<CapturedJpeg> &images,
                               std::string *visitor_id,
                               std::string *error_code) = 0;
  // Runs only on Cv75Integration's renewal worker, never an RTSA callback.
  // The implementation calls N1's token endpoint and returns only the short-
  // lived RTC token. It must not persist or log the token.
  virtual bool fetch_rtc_token(std::string *token,
                               std::string *error_code) = 0;
};

// Shared integration logic. This contains no CV75 vendor headers and can be
// unit-tested on Linux. A thin HTTP adapter maps REST JSON to these methods.
class Cv75Integration final : public simulator::MediaTransportObserver {
 public:
  Cv75Integration(Cv75Platform &platform, N1VisitorClient &n1_client,
                  simulator::MediaTransport &transport);
  ~Cv75Integration() override;

  Cv75Integration(const Cv75Integration &) = delete;
  Cv75Integration &operator=(const Cv75Integration &) = delete;

  bool start();
  void stop();

  // Returns false for validation failure, duplicate request ID, or a full
  // queue. The HTTP adapter maps true → 202 and false → 400/409/429.
  bool request_capture(CaptureCommand command, std::string *error_code);
  bool capture_status(const std::string &request_id,
                      CaptureJobStatus *status) const;
  bool apply_label(const std::string &registration_id,
                   const std::string &display_name,
                   std::string *error_code);
  void clear_label(const std::string &registration_id);
  // This gates only RTSA PCM publication. Cv75Platform keeps the microphone,
  // AEC, AGC and NS pipeline running continuously.
  bool set_audio_uplink(const std::string &conversation_id, bool enabled,
                        std::int64_t expires_at_ms,
                        std::string *error_code);
  AudioUplinkStatus audio_uplink_status() const;
  DeviceHealth health() const;

  void on_convoai_pcm(std::uint32_t remote_uid,
                      const std::uint8_t *data, std::size_t size,
                      int sample_rate_hz, int channels,
                      int duration_ms) override;
  void on_target_bitrate(std::uint32_t target_bps) override;
  void on_key_frame_requested(std::uint32_t remote_uid) override;
  void on_token_will_expire() override;
  void on_rtm_message(const char *source_uid, const char *channel,
                      const char *custom_type, const std::uint8_t *data,
                      std::size_t size) override;

 private:
  struct QueuedH264 {
    std::vector<std::uint8_t> data;
    bool key_frame{false};
    std::int64_t monotonic_timestamp_ms{0};
  };
  struct QueuedPcm16 {
    std::vector<std::uint8_t> data;
    std::int64_t monotonic_timestamp_ms{0};
  };

  void enqueue_h264(const H264AccessUnit &frame);
  void enqueue_pcm16(const Pcm16Frame &frame);
  void video_send_loop();
  void audio_send_loop();
  void audio_gate_expiry_loop();
  void rtm_publish_loop();
  void enqueue_rtm_state(std::string message);
  bool audio_uplink_open() const;
  void capture_loop();
  void token_renewal_loop();
  void publish_capture_state(const CaptureCommand &command,
                             const char *state,
                             const std::string &visitor_id = "",
                             const std::string &error_code = "");
  void publish_label_state(const std::string &registration_id,
                           const char *state);

  Cv75Platform &platform_;
  N1VisitorClient &n1_client_;
  simulator::MediaTransport &transport_;
  mutable std::mutex queue_mutex_;
  std::condition_variable queue_ready_;
  std::deque<CaptureCommand> capture_queue_;
  std::vector<std::string> accepted_request_ids_;
  std::unordered_map<std::string, CaptureJobStatus> capture_jobs_;
  std::thread capture_worker_;
  mutable std::mutex media_mutex_;
  std::condition_variable video_ready_;
  std::condition_variable audio_ready_;
  std::deque<QueuedH264> video_queue_;
  std::deque<QueuedPcm16> audio_queue_;
  std::uint64_t video_frames_dropped_{0};
  std::uint64_t audio_frames_dropped_{0};
  std::atomic<std::uint64_t> audio_frames_gated_{0};
  std::thread video_sender_;
  std::thread audio_sender_;
  std::atomic<bool> audio_uplink_enabled_{false};
  std::atomic<std::int64_t> audio_uplink_expires_at_ms_{0};
  mutable std::mutex conversation_mutex_;
  // Serializes ConvoAI PCM enqueue against speaker reset. Once disable/reset
  // returns, a late remote-audio callback cannot enqueue another frame.
  std::mutex speaker_mutex_;
  std::condition_variable audio_gate_ready_;
  std::string conversation_id_;
  std::thread audio_gate_expiry_worker_;
  std::mutex rtm_publish_mutex_;
  std::condition_variable rtm_publish_ready_;
  std::deque<std::string> rtm_publish_queue_;
  std::thread rtm_publisher_;
  std::mutex token_mutex_;
  std::condition_variable token_ready_;
  bool token_renewal_requested_{false};
  std::thread token_renewal_worker_;
  std::atomic<bool> running_{false};
  std::atomic<bool> rtc_started_{false};
  static constexpr std::size_t kMaxCaptureQueue = 8;
  static constexpr std::size_t kMaxVideoQueue = 8;
  static constexpr std::size_t kMaxAudioQueue = 50;
  static constexpr std::size_t kMaxRtmPublishQueue = 32;
};

const char *capture_kind_name(CaptureKind kind);

}  // namespace ces_vlog::cv75
