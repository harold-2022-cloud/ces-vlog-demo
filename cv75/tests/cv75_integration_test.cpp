#include "ces_vlog/cv75_integration.h"

#include <atomic>
#include <cassert>
#include <chrono>
#include <cstdint>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace {

using ces_vlog::cv75::CaptureCommand;
using ces_vlog::cv75::CaptureJobStatus;
using ces_vlog::cv75::CaptureKind;
using ces_vlog::cv75::CaptureQuality;
using ces_vlog::cv75::CapturedJpeg;
using ces_vlog::cv75::ConversationState;
using ces_vlog::cv75::ConvoAiSessionClient;
using ces_vlog::cv75::Cv75Integration;
using ces_vlog::cv75::Cv75Platform;
using ces_vlog::cv75::DeviceHealth;
using ces_vlog::cv75::H264AccessUnit;
using ces_vlog::cv75::N1VlogClient;
using ces_vlog::cv75::Pcm16Frame;
using ces_vlog::cv75::VisitorRegistration;

template <typename Predicate>
bool wait_until(Predicate predicate) {
  const auto deadline =
      std::chrono::steady_clock::now() + std::chrono::seconds(2);
  while (!predicate() && std::chrono::steady_clock::now() < deadline) {
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
  }
  return predicate();
}

class FakeVideoTransport final : public simulator::MediaTransport {
 public:
  const char *name() const override { return "fixed-video-rtc"; }
  void set_observer(simulator::MediaTransportObserver *observer) override {
    observer_ = observer;
  }
  void start() override { started_ = true; }
  bool send_h264(const std::uint8_t *, std::size_t, bool,
                 std::int64_t) override {
    ++video_frames;
    return started_;
  }
  bool send_pcm16(const std::uint8_t *, std::size_t,
                  std::int64_t) override {
    ++unexpected_audio_frames;
    return false;
  }
  std::uint64_t received_audio_bytes() const override { return 0; }
  bool rtm_ready() const override { return false; }
  bool publish_rtm(const std::string &) override { return false; }
  bool renew_token(const std::string &token) override {
    if (!started_ || token.empty()) return false;
    ++renewed_tokens;
    return true;
  }
  void stop() override { started_ = false; }

  simulator::MediaTransportObserver *observer_{nullptr};
  std::atomic<int> video_frames{0};
  std::atomic<int> unexpected_audio_frames{0};
  std::atomic<int> renewed_tokens{0};
  bool started_{false};
};

class FakePlatform final : public Cv75Platform {
 public:
  bool start(H264Callback h264_callback, PcmCallback pcm_callback) override {
    h264_callback_ = std::move(h264_callback);
    pcm_callback_ = std::move(pcm_callback);
    started_ = true;
    return true;
  }
  void stop() override { started_ = false; }
  bool set_visitor_label(const VisitorRegistration &visitor) override {
    label = visitor.display_name;
    label_visitor_id = visitor.visitor_id;
    return true;
  }
  bool capture_jpeg(CaptureKind, CapturedJpeg *output,
                    CaptureQuality *quality) override {
    output->bytes = {0xff, 0xd8, 0x01, 0xff, 0xd9};
    output->captured_at_ms = 1234;
    if (reject_next_capture.exchange(false)) {
      quality->accepted = false;
      quality->reasons = {"face_occluded"};
    } else {
      quality->accepted = true;
      quality->reasons.clear();
    }
    return true;
  }
  void enqueue_speaker_pcm(const std::uint8_t *, std::size_t size, int, int,
                           int) override {
    speaker_bytes += size;
  }
  void reset_speaker() override {
    speaker_bytes = 0;
    ++speaker_reset_count;
  }
  void enqueue_encoder_bitrate(std::uint32_t value) override {
    bitrate = value;
  }
  void enqueue_force_idr() override { ++force_idr_count; }
  DeviceHealth health() const override {
    DeviceHealth health;
    health.camera_ready = started_;
    health.encoder_ready = started_;
    health.microphone_ready = started_;
    health.speaker_ready = started_;
    health.tpu_ready = started_;
    return health;
  }
  void emit_media() {
    const std::uint8_t h264[] = {0, 0, 0, 1, 0x65};
    h264_callback_(H264AccessUnit{h264, sizeof(h264), true, 10});
    std::vector<std::uint8_t> pcm(640);
    pcm_callback_(Pcm16Frame{pcm.data(), pcm.size(), 20, 16000, 1, 20});
  }

  H264Callback h264_callback_;
  PcmCallback pcm_callback_;
  std::string label;
  std::string label_visitor_id;
  std::atomic<bool> reject_next_capture{false};
  std::atomic<std::size_t> speaker_bytes{0};
  std::atomic<int> speaker_reset_count{0};
  std::atomic<std::uint32_t> bitrate{0};
  std::atomic<int> force_idr_count{0};
  bool started_{false};
};

class FakeN1Client final : public N1VlogClient {
 public:
  bool post_capture_result(const CaptureCommand &, const CapturedJpeg *image,
                           const CaptureQuality &quality,
                           std::string *error_code) override {
    if (quality.accepted) assert(image != nullptr && !image->bytes.empty());
    if (!quality.accepted) assert(image == nullptr && !quality.reasons.empty());
    last_quality_accepted = quality.accepted;
    ++callbacks;
    error_code->clear();
    return true;
  }
  bool fetch_video_rtc_token(std::string *token,
                             std::string *error_code) override {
    *token = "short-lived-video-token";
    error_code->clear();
    return true;
  }

  std::atomic<int> callbacks{0};
  std::atomic<bool> last_quality_accepted{false};
};

class FakeConvoAiClient final : public ConvoAiSessionClient {
 public:
  bool start(const VisitorRegistration &, ConversationState *state,
             std::string *error_code) override {
    const int sequence = ++starts;
    state->conversation_id = "conv_test_" + std::to_string(sequence);
    state->rtc_channel = "ces-vlog-conv-" + state->conversation_id;
    state->cv75_uid = static_cast<std::uint32_t>(1000 + sequence);
    state->bot_uid = static_cast<std::uint32_t>(9000 + sequence);
    state->agent_id = "agent-test-" + std::to_string(sequence);
    state->started_at_ms = sequence;
    active = true;
    error_code->clear();
    return true;
  }
  bool send_pcm16(const Pcm16Frame &frame) override {
    if (!active) return false;
    microphone_bytes += frame.size;
    return true;
  }
  bool stop(const ConversationState &, std::string *error_code) override {
    ++stops;
    active = false;
    error_code->clear();
    return true;
  }

  std::atomic<int> starts{0};
  std::atomic<int> stops{0};
  std::atomic<std::size_t> microphone_bytes{0};
  std::atomic<bool> active{false};
};

}  // namespace

int main() {
  FakePlatform platform;
  FakeN1Client n1;
  FakeConvoAiClient convoai;
  FakeVideoTransport video;
  Cv75Integration integration(platform, n1, convoai, video);
  assert(video.observer_ == &integration);
  assert(integration.start());

  platform.emit_media();
  assert(wait_until([&] { return video.video_frames == 1; }));
  assert(convoai.microphone_bytes == 0);
  assert(video.unexpected_audio_frames == 0);

  std::string error;
  const VisitorRegistration visitor{"reg_test123456789",
                                    "vis_test123456789", "Alex"};
  assert(integration.register_visitor(visitor, &error));
  assert(platform.label == "Alex");
  assert(platform.label_visitor_id == visitor.visitor_id);

  CaptureCommand portrait{visitor.registration_id,
                          visitor.visitor_id,
                          "cap_portrait123456",
                          CaptureKind::kPortrait,
                          1,
                          "https://n1.local/api/capture-results"};
  assert(integration.request_capture(portrait, &error));
  assert(wait_until([&] { return n1.callbacks == 1; }));
  CaptureJobStatus capture;
  assert(integration.capture_status(portrait.capture_id, &capture));
  assert(capture.state == "stored");
  assert(capture.quality.accepted);

  platform.reject_next_capture = true;
  CaptureCommand retake = portrait;
  retake.capture_id = "cap_portrait234567";
  retake.revision = 2;
  assert(integration.request_capture(retake, &error));
  assert(wait_until([&] { return n1.callbacks == 2; }));
  assert(integration.capture_status(retake.capture_id, &capture));
  assert(capture.state == "rejected");
  assert(!capture.quality.accepted);
  assert(capture.quality.reasons.front() == "face_occluded");

  ConversationState conversation;
  assert(integration.start_conversation(visitor.registration_id,
                                        visitor.visitor_id, &conversation,
                                        &error));
  assert(conversation.state == "active");
  assert(conversation.rtc_channel.find(conversation.conversation_id) !=
         std::string::npos);
  assert(!conversation.agent_id.empty());
  platform.emit_media();
  assert(wait_until([&] { return convoai.microphone_bytes == 640; }));

  std::vector<std::uint8_t> remote_pcm(640);
  integration.on_convoai_pcm(conversation.bot_uid, remote_pcm.data(),
                             remote_pcm.size(), 16000, 1, 20);
  assert(platform.speaker_bytes == 640);
  integration.on_convoai_pcm(conversation.bot_uid + 1, remote_pcm.data(),
                             remote_pcm.size(), 16000, 1, 20);
  assert(platform.speaker_bytes == 640);

  integration.on_target_bitrate(2'000'000);
  integration.on_key_frame_requested(4001);
  integration.on_token_will_expire();
  assert(wait_until([&] { return video.renewed_tokens == 1; }));
  assert(platform.bitrate == 2'000'000);
  assert(platform.force_idr_count == 1);

  ConversationState ended;
  assert(integration.stop_conversation(conversation.conversation_id, &ended,
                                       &error));
  assert(ended.state == "ended");
  assert(ended.speaker_reset);
  assert(ended.audio_queues_cleared);
  assert(platform.speaker_reset_count >= 1);
  assert(platform.speaker_bytes == 0);
  const auto sent_before_stop = convoai.microphone_bytes.load();
  platform.emit_media();
  std::this_thread::sleep_for(std::chrono::milliseconds(30));
  assert(convoai.microphone_bytes == sent_before_stop);
  assert(video.video_frames == 3);

  const VisitorRegistration second{"reg_test234567890",
                                   "vis_test234567890", "Bea"};
  assert(integration.register_visitor(second, &error));
  ConversationState second_conversation;
  assert(integration.start_conversation(second.registration_id,
                                        second.visitor_id,
                                        &second_conversation, &error));
  assert(second_conversation.conversation_id != conversation.conversation_id);
  assert(second_conversation.rtc_channel != conversation.rtc_channel);
  assert(second_conversation.agent_id != conversation.agent_id);

  const DeviceHealth health = integration.health();
  assert(health.camera_ready);
  assert(health.video_rtc_joined);
  assert(health.conversation_active);
  assert(health.audio_frames_gated >= 2);
  integration.stop();
  assert(convoai.stops == 2);
  return 0;
}
