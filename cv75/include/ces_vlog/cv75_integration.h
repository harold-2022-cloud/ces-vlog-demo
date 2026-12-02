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

struct VisitorRegistration {
  std::string registration_id;
  std::string visitor_id;
  std::string display_name;
};

struct CaptureCommand {
  std::string registration_id;
  std::string visitor_id;
  std::string capture_id;
  CaptureKind kind{CaptureKind::kPortrait};
  std::uint32_t revision{1};
  std::string result_url;
};

struct CapturedJpeg {
  std::vector<std::uint8_t> bytes;
  std::int64_t captured_at_ms{0};
  std::int64_t capture_monotonic_ns{0};
};

struct CaptureQuality {
  bool accepted{false};
  std::vector<std::string> reasons;
};

struct CaptureJobStatus {
  std::string capture_id;
  std::string state;
  CaptureQuality quality;
  std::string error_code;
};

struct ConversationState {
  std::string conversation_id;
  std::string registration_id;
  std::string visitor_id;
  std::string state;
  std::string rtc_channel;
  std::uint32_t cv75_uid{0};
  std::uint32_t bot_uid{0};
  std::string agent_id;
  std::int64_t started_at_ms{0};
  std::int64_t ended_at_ms{0};
  bool speaker_reset{false};
  bool audio_queues_cleared{false};
};

struct DeviceHealth {
  bool camera_ready{false};
  bool encoder_ready{false};
  bool microphone_ready{false};
  bool speaker_ready{false};
  bool tpu_ready{false};
  bool video_rtc_joined{false};
  bool conversation_active{false};
  std::size_t capture_queue_depth{0};
  std::size_t video_queue_depth{0};
  std::size_t audio_queue_depth{0};
  std::uint64_t video_frames_dropped{0};
  std::uint64_t audio_frames_dropped{0};
  std::uint64_t audio_frames_gated{0};
};

// CV75 BSP boundary. The microphone may remain open continuously, but PCM is
// forwarded only while an isolated visitor conversation is active.
class Cv75Platform {
 public:
  using H264Callback = std::function<void(const H264AccessUnit &)>;
  using PcmCallback = std::function<void(const Pcm16Frame &)>;

  virtual ~Cv75Platform() = default;
  virtual bool start(H264Callback h264_callback,
                     PcmCallback pcm_callback) = 0;
  virtual void stop() = 0;
  virtual bool set_visitor_label(const VisitorRegistration &visitor) = 0;
  virtual bool capture_jpeg(CaptureKind kind, CapturedJpeg *output,
                            CaptureQuality *quality) = 0;
  virtual void enqueue_speaker_pcm(const std::uint8_t *data, std::size_t size,
                                   int sample_rate_hz, int channels,
                                   int duration_ms) = 0;
  virtual void reset_speaker() = 0;
  virtual void enqueue_encoder_bitrate(std::uint32_t target_bps) = 0;
  virtual void enqueue_force_idr() = 0;
  virtual DeviceHealth health() const = 0;
};

// N1 is used only for accepted/rejected capture callbacks and renewal of the
// fixed annotated-video RTC token. It never controls CV75 conversation audio.
class N1VlogClient {
 public:
  virtual ~N1VlogClient() = default;
  virtual bool post_capture_result(const CaptureCommand &command,
                                   const CapturedJpeg *image,
                                   const CaptureQuality &quality,
                                   std::string *error_code) = 0;
  virtual bool fetch_video_rtc_token(std::string *token,
                                     std::string *error_code) = 0;
};

// CV75 implementation boundary for per-visitor ConvoAI REST + audio RTC.
// start() must obtain a short-lived RTC token for the fresh audio channel,
// authorize ConvoAI /start with a device-side access token, join that channel,
// and return conversation/Agent/bot identifiers. stop() must authorize
// ConvoAI /stop and leave/destroy the audio RTC instance. Fixed-video and
// per-conversation-audio RTC tokens are different. Credentials must never be
// returned to Web, stored in the N1 Vlog database, or written to logs.
class ConvoAiSessionClient {
 public:
  virtual ~ConvoAiSessionClient() = default;
  virtual bool start(const VisitorRegistration &visitor,
                     ConversationState *state,
                     std::string *error_code) = 0;
  virtual bool send_pcm16(const Pcm16Frame &frame) = 0;
  virtual bool stop(const ConversationState &state,
                    std::string *error_code) = 0;
};

class Cv75Integration final : public simulator::MediaTransportObserver {
 public:
  Cv75Integration(Cv75Platform &platform, N1VlogClient &n1_client,
                  ConvoAiSessionClient &convoai_client,
                  simulator::MediaTransport &video_transport);
  ~Cv75Integration() override;

  Cv75Integration(const Cv75Integration &) = delete;
  Cv75Integration &operator=(const Cv75Integration &) = delete;

  bool start();
  void stop();
  bool register_visitor(VisitorRegistration visitor,
                        std::string *error_code);
  bool request_capture(CaptureCommand command, std::string *error_code);
  bool capture_status(const std::string &capture_id,
                      CaptureJobStatus *status) const;
  bool start_conversation(const std::string &registration_id,
                          const std::string &visitor_id,
                          ConversationState *state,
                          std::string *error_code);
  bool stop_conversation(const std::string &conversation_id,
                         ConversationState *state,
                         std::string *error_code);
  bool conversation_state(const std::string &conversation_id,
                          ConversationState *state) const;
  DeviceHealth health() const;

  // The conversation audio transport forwards remote bot PCM here. The fixed
  // video transport uses the remaining observer callbacks.
  void on_convoai_pcm(std::uint32_t remote_uid,
                      const std::uint8_t *data, std::size_t size,
                      int sample_rate_hz, int channels,
                      int duration_ms) override;
  void on_target_bitrate(std::uint32_t target_bps) override;
  void on_key_frame_requested(std::uint32_t remote_uid) override;
  void on_token_will_expire() override;

 private:
  struct QueuedH264 {
    std::vector<std::uint8_t> data;
    bool key_frame{false};
    std::int64_t monotonic_timestamp_ms{0};
  };
  struct QueuedPcm16 {
    std::vector<std::uint8_t> data;
    std::int64_t monotonic_timestamp_ms{0};
    int sample_rate_hz{16000};
    int channels{1};
    int duration_ms{20};
  };

  void enqueue_h264(const H264AccessUnit &frame);
  void enqueue_pcm16(const Pcm16Frame &frame);
  void video_send_loop();
  void audio_send_loop();
  void capture_loop();
  void token_renewal_loop();
  void end_active_conversation();

  Cv75Platform &platform_;
  N1VlogClient &n1_client_;
  ConvoAiSessionClient &convoai_client_;
  simulator::MediaTransport &video_transport_;
  std::atomic<bool> running_{false};
  std::atomic<bool> video_rtc_started_{false};

  mutable std::mutex visitor_mutex_;
  std::unordered_map<std::string, VisitorRegistration> visitors_;

  mutable std::mutex capture_mutex_;
  std::condition_variable capture_ready_;
  std::deque<CaptureCommand> capture_queue_;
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

  mutable std::mutex conversation_mutex_;
  std::unordered_map<std::string, ConversationState> conversations_;
  std::string active_conversation_id_;
  std::mutex speaker_mutex_;

  std::mutex token_mutex_;
  std::condition_variable token_ready_;
  bool token_renewal_requested_{false};
  std::thread token_renewal_worker_;

  static constexpr std::size_t kMaxCaptureQueue = 8;
  static constexpr std::size_t kMaxVideoQueue = 8;
  static constexpr std::size_t kMaxAudioQueue = 50;
};

const char *capture_kind_name(CaptureKind kind);

}  // namespace ces_vlog::cv75
