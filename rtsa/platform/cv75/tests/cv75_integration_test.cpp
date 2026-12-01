#include "ces_vlog/cv75_integration.h"

#include <atomic>
#include <cassert>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace {

using ces_vlog::cv75::CaptureCommand;
using ces_vlog::cv75::CaptureItem;
using ces_vlog::cv75::CaptureJobStatus;
using ces_vlog::cv75::CaptureKind;
using ces_vlog::cv75::CapturedJpeg;
using ces_vlog::cv75::Cv75Integration;
using ces_vlog::cv75::Cv75Platform;
using ces_vlog::cv75::DeviceHealth;
using ces_vlog::cv75::H264AccessUnit;
using ces_vlog::cv75::N1VisitorClient;
using ces_vlog::cv75::Pcm16Frame;

class FakeTransport final : public simulator::MediaTransport {
 public:
  const char *name() const override { return "fake-rtsa"; }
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
    ++audio_frames;
    return started_;
  }
  std::uint64_t received_audio_bytes() const override { return 0; }
  bool rtm_ready() const override { return started_; }
  bool publish_rtm(const std::string &message) override {
    std::lock_guard<std::mutex> lock(mutex_);
    rtm_messages.push_back(message);
    return started_;
  }
  bool renew_token(const std::string &token) override {
    if (!started_ || token.empty()) return false;
    ++renewed_tokens;
    return true;
  }
  void stop() override { started_ = false; }

  simulator::MediaTransportObserver *observer_{nullptr};
  std::atomic<int> video_frames{0};
  std::atomic<int> audio_frames{0};
  std::atomic<int> renewed_tokens{0};
  std::vector<std::string> rtm_messages;
  std::mutex mutex_;
  bool started_{false};
};

class FakePlatform final : public Cv75Platform {
 public:
  bool start(H264Callback h264_callback,
             PcmCallback pcm_callback) override {
    h264_callback_ = std::move(h264_callback);
    pcm_callback_ = std::move(pcm_callback);
    started_ = true;
    return true;
  }
  void stop() override { started_ = false; }
  bool set_visitor_label(const std::string &registration_id,
                         const std::string &display_name) override {
    label_registration = registration_id;
    label_name = display_name;
    return true;
  }
  void clear_visitor_label(const std::string &registration_id) override {
    cleared_registration = registration_id;
  }
  bool capture_jpeg(CaptureKind, CapturedJpeg *output) override {
    output->bytes = {0xff, 0xd8, 0x01, 0xff, 0xd9};
    output->captured_at_ms = 1234;
    output->capture_monotonic_ns = 5678;
    return true;
  }
  void enqueue_speaker_pcm(const std::uint8_t *, std::size_t size, int,
                           int, int) override {
    speaker_bytes += size;
  }
  void reset_speaker() override {
    speaker_bytes = 0;
    ++speaker_reset_count;
  }
  void enqueue_encoder_bitrate(std::uint32_t target_bps) override {
    bitrate = target_bps;
  }
  void enqueue_force_idr() override { ++force_idr_count; }
  void enqueue_rtm_message(const std::uint8_t *, std::size_t size,
                           const std::string &) override {
    rtm_received_bytes += size;
  }
  DeviceHealth health() const override {
    DeviceHealth value;
    value.camera_ready = started_;
    value.encoder_ready = started_;
    value.microphone_ready = started_;
    value.speaker_ready = started_;
    value.tpu_ready = started_;
    return value;
  }

  void emit_media() {
    const std::uint8_t h264[] = {0, 0, 0, 1, 0x65};
    h264_callback_(H264AccessUnit{h264, sizeof(h264), true, 10});
    std::vector<std::uint8_t> pcm(640);
    pcm_callback_(Pcm16Frame{pcm.data(), pcm.size(), 20, 16000, 1, 20});
  }

  H264Callback h264_callback_;
  PcmCallback pcm_callback_;
  std::string label_registration;
  std::string label_name;
  std::string cleared_registration;
  std::atomic<std::size_t> speaker_bytes{0};
  std::atomic<int> speaker_reset_count{0};
  std::atomic<std::uint32_t> bitrate{0};
  std::atomic<int> force_idr_count{0};
  std::atomic<std::size_t> rtm_received_bytes{0};
  bool started_{false};
};

class FakeN1Client final : public N1VisitorClient {
 public:
  bool upload_captures(const CaptureCommand &,
                       const std::vector<CapturedJpeg> &images,
                       std::string *visitor_id,
                       std::string *error_code) override {
    assert(images.size() == 2);
    *visitor_id = "vis_test123456789";
    error_code->clear();
    {
      std::lock_guard<std::mutex> lock(mutex_);
      ++upload_count;
    }
    uploaded_.notify_all();
    return true;
  }
  bool fetch_rtc_token(std::string *token,
                       std::string *error_code) override {
    ++renewal_count;
    *token = "short-lived-test-token";
    error_code->clear();
    return true;
  }

  bool wait_for_upload() {
    std::unique_lock<std::mutex> lock(mutex_);
    return uploaded_.wait_for(lock, std::chrono::seconds(2),
                              [&] { return upload_count != 0; });
  }

  std::mutex mutex_;
  std::condition_variable uploaded_;
  int upload_count{0};
  std::atomic<int> renewal_count{0};
};

}  // namespace

int main() {
  FakePlatform platform;
  FakeN1Client n1;
  FakeTransport transport;
  Cv75Integration integration(platform, n1, transport);
  assert(transport.observer_ == &integration);
  assert(integration.start());

  platform.emit_media();
  const auto media_deadline =
      std::chrono::steady_clock::now() + std::chrono::seconds(2);
  while ((transport.video_frames == 0 || transport.audio_frames == 0) &&
         std::chrono::steady_clock::now() < media_deadline) {
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
  }
  assert(transport.video_frames == 1);
  assert(transport.audio_frames == 0);

  std::string error;
  assert(integration.set_audio_uplink(
      "conv_test123456789", true,
      std::chrono::duration_cast<std::chrono::milliseconds>(
          std::chrono::system_clock::now().time_since_epoch())
              .count() +
          60000,
      &error));
  platform.emit_media();
  const auto gated_media_deadline =
      std::chrono::steady_clock::now() + std::chrono::seconds(2);
  while (transport.audio_frames == 0 &&
         std::chrono::steady_clock::now() < gated_media_deadline) {
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
  }
  assert(transport.video_frames == 2);
  assert(transport.audio_frames == 1);

  std::vector<std::uint8_t> reply(640);
  transport.observer_->on_convoai_pcm(9001, reply.data(), reply.size(), 16000,
                                      1, 20);
  transport.observer_->on_target_bitrate(2'000'000);
  transport.observer_->on_key_frame_requested(5001);
  transport.observer_->on_token_will_expire();
  const std::uint8_t rtm[] = {'{', '}'};
  transport.observer_->on_rtm_message("5002", "ces-vlog-live",
                                      "ces-vlog-status", rtm, sizeof(rtm));
  assert(platform.speaker_bytes == 640);
  assert(platform.bitrate == 2'000'000);
  assert(platform.force_idr_count == 1);
  assert(platform.rtm_received_bytes == sizeof(rtm));
  const auto renew_deadline =
      std::chrono::steady_clock::now() + std::chrono::seconds(2);
  while (transport.renewed_tokens == 0 &&
         std::chrono::steady_clock::now() < renew_deadline) {
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
  }
  assert(n1.renewal_count == 1);
  assert(transport.renewed_tokens == 1);

  CaptureCommand command;
  command.request_id = "req_test123456789";
  command.registration_id = "reg_test123456789";
  command.display_name = "Alex";
  command.n1_upload_url = "https://n1.local/api/v1/visitors";
  command.captures = {
      CaptureItem{"cap_fullbody123456", CaptureKind::kFullBody},
      CaptureItem{"cap_portrait123456", CaptureKind::kPortrait},
  };
  assert(integration.request_capture(command, &error));
  CaptureJobStatus job;
  assert(integration.capture_status(command.request_id, &job));
  assert(job.state == "queued" || job.state == "capturing" ||
         job.state == "uploading" || job.state == "stored");
  assert(n1.wait_for_upload());
  assert(integration.capture_status(command.request_id, &job));
  assert(job.state == "stored");
  assert(job.visitor_id == "vis_test123456789");
  assert(platform.label_registration == command.registration_id);
  assert(platform.label_name == command.display_name);

  assert(!integration.request_capture(command, &error));
  assert(error == "duplicate_request_id");
  assert(integration.apply_label(command.registration_id, "Alex Updated",
                                 &error));
  assert(platform.label_name == "Alex Updated");
  integration.clear_label(command.registration_id);
  assert(platform.cleared_registration == command.registration_id);

  const DeviceHealth health = integration.health();
  assert(health.camera_ready);
  assert(health.rtc_joined);
  assert(health.rtm_ready);
  assert(health.audio_uplink_enabled);
  assert(health.video_queue_depth == 0);
  assert(health.audio_queue_depth == 0);
  assert(health.video_frames_dropped == 0);
  assert(health.audio_frames_dropped == 0);
  assert(health.audio_frames_gated >= 1);

  assert(integration.set_audio_uplink("conv_test123456789", false, 0,
                                      &error));
  assert(!integration.audio_uplink_status().enabled);
  assert(platform.speaker_reset_count == 1);
  assert(platform.speaker_bytes == 0);
  transport.observer_->on_convoai_pcm(9001, reply.data(), reply.size(), 16000,
                                      1, 20);
  platform.emit_media();
  std::this_thread::sleep_for(std::chrono::milliseconds(20));
  assert(platform.speaker_bytes == 0);
  assert(transport.audio_frames == 1);
  assert(transport.video_frames == 3);

  // If Browser/N1 disappears without DELETE, the device-local expiry must
  // close RTSA PCM and reset buffered/current speaker playback.
  assert(integration.set_audio_uplink(
      "conv_expiry123456789", true,
      std::chrono::duration_cast<std::chrono::milliseconds>(
          std::chrono::system_clock::now().time_since_epoch())
              .count() +
          150,
      &error));
  transport.observer_->on_convoai_pcm(9001, reply.data(), reply.size(), 16000,
                                      1, 20);
  assert(platform.speaker_bytes == 640);
  const auto expiry_deadline =
      std::chrono::steady_clock::now() + std::chrono::seconds(2);
  while (platform.speaker_reset_count < 2 &&
         std::chrono::steady_clock::now() < expiry_deadline) {
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
  assert(!integration.audio_uplink_status().enabled);
  assert(platform.speaker_reset_count >= 2);
  assert(platform.speaker_bytes == 0);
  transport.observer_->on_convoai_pcm(9001, reply.data(), reply.size(), 16000,
                                      1, 20);
  platform.emit_media();
  std::this_thread::sleep_for(std::chrono::milliseconds(20));
  assert(platform.speaker_bytes == 0);
  assert(transport.audio_frames == 1);
  assert(transport.video_frames == 4);

  integration.stop();
  return 0;
}
