#include "ces_vlog/cv75_integration.h"

#include <algorithm>
#include <chrono>
#include <sstream>
#include <utility>

namespace ces_vlog::cv75 {
namespace {

bool has_prefix(const std::string &value, const char *prefix) {
  return value.rfind(prefix, 0) == 0;
}

std::int64_t wall_clock_ms() {
  return std::chrono::duration_cast<std::chrono::milliseconds>(
             std::chrono::system_clock::now().time_since_epoch())
      .count();
}

std::string json_escape(const std::string &value) {
  std::ostringstream output;
  for (const unsigned char byte : value) {
    switch (byte) {
      case '"':
        output << "\\\"";
        break;
      case '\\':
        output << "\\\\";
        break;
      case '\n':
        output << "\\n";
        break;
      case '\r':
        output << "\\r";
        break;
      case '\t':
        output << "\\t";
        break;
      default:
        if (byte >= 0x20) output << static_cast<char>(byte);
        break;
    }
  }
  return output.str();
}

}  // namespace

const char *capture_kind_name(CaptureKind kind) {
  return kind == CaptureKind::kFullBody ? "full_body" : "portrait";
}

Cv75Integration::Cv75Integration(Cv75Platform &platform,
                                 N1VisitorClient &n1_client,
                                 simulator::MediaTransport &transport)
    : platform_(platform), n1_client_(n1_client), transport_(transport) {
  transport_.set_observer(this);
}

Cv75Integration::~Cv75Integration() { stop(); }

bool Cv75Integration::start() {
  if (running_.exchange(true)) return false;
  audio_uplink_enabled_ = false;
  audio_uplink_expires_at_ms_ = 0;
  try {
    transport_.start();
    rtc_started_ = true;
  } catch (...) {
    running_ = false;
    throw;
  }

  const bool platform_started = platform_.start(
      [this](const H264AccessUnit &frame) {
        enqueue_h264(frame);
      },
      [this](const Pcm16Frame &frame) {
        enqueue_pcm16(frame);
      });
  if (!platform_started) {
    running_ = false;
    transport_.stop();
    rtc_started_ = false;
    return false;
  }

  video_sender_ = std::thread(&Cv75Integration::video_send_loop, this);
  audio_sender_ = std::thread(&Cv75Integration::audio_send_loop, this);
  audio_gate_expiry_worker_ =
      std::thread(&Cv75Integration::audio_gate_expiry_loop, this);
  rtm_publisher_ = std::thread(&Cv75Integration::rtm_publish_loop, this);
  capture_worker_ = std::thread(&Cv75Integration::capture_loop, this);
  token_renewal_worker_ =
      std::thread(&Cv75Integration::token_renewal_loop, this);
  transport_.publish_rtm(
      "{\"schema_version\":1,\"type\":\"device.ready\","
      "\"device_type\":\"cv75\",\"rtc_state\":\"joined\"}");
  return true;
}

void Cv75Integration::stop() {
  if (!running_.exchange(false)) return;
  audio_uplink_enabled_ = false;
  audio_uplink_expires_at_ms_ = 0;
  {
    std::lock_guard<std::mutex> lock(speaker_mutex_);
    platform_.reset_speaker();
  }
  platform_.stop();
  {
    std::lock_guard<std::mutex> lock(queue_mutex_);
    capture_queue_.clear();
  }
  {
    std::lock_guard<std::mutex> lock(media_mutex_);
    video_queue_.clear();
    audio_queue_.clear();
  }
  {
    std::lock_guard<std::mutex> lock(rtm_publish_mutex_);
    rtm_publish_queue_.clear();
  }
  queue_ready_.notify_all();
  video_ready_.notify_all();
  audio_ready_.notify_all();
  audio_gate_ready_.notify_all();
  rtm_publish_ready_.notify_all();
  token_ready_.notify_all();
  if (video_sender_.joinable()) video_sender_.join();
  if (audio_sender_.joinable()) audio_sender_.join();
  if (audio_gate_expiry_worker_.joinable()) {
    audio_gate_expiry_worker_.join();
  }
  if (rtm_publisher_.joinable()) rtm_publisher_.join();
  if (capture_worker_.joinable()) capture_worker_.join();
  if (token_renewal_worker_.joinable()) token_renewal_worker_.join();
  transport_.stop();
  rtc_started_ = false;
}

bool Cv75Integration::request_capture(CaptureCommand command,
                                      std::string *error_code) {
  auto reject = [&](const char *code) {
    if (error_code != nullptr) *error_code = code;
    return false;
  };
  if (!running_) return reject("device_not_ready");
  if (!has_prefix(command.request_id, "req_") ||
      !has_prefix(command.registration_id, "reg_") ||
      command.display_name.empty() || command.display_name.size() > 80 ||
      command.n1_upload_url.empty() || command.captures.empty() ||
      command.captures.size() > 2) {
    return reject("invalid_capture_command");
  }

  bool full_body_seen = false;
  bool portrait_seen = false;
  for (const auto &capture : command.captures) {
    if (!has_prefix(capture.capture_id, "cap_")) {
      return reject("invalid_capture_id");
    }
    bool &seen = capture.kind == CaptureKind::kFullBody ? full_body_seen
                                                        : portrait_seen;
    if (seen) return reject("duplicate_capture_kind");
    seen = true;
  }

  {
    std::lock_guard<std::mutex> lock(queue_mutex_);
    if (capture_queue_.size() >= kMaxCaptureQueue) {
      return reject("capture_queue_full");
    }
    if (std::find(accepted_request_ids_.begin(), accepted_request_ids_.end(),
                  command.request_id) != accepted_request_ids_.end()) {
      return reject("duplicate_request_id");
    }
    accepted_request_ids_.push_back(command.request_id);
    if (accepted_request_ids_.size() > 1024) {
      for (auto iterator = accepted_request_ids_.begin();
           iterator != accepted_request_ids_.begin() + 256; ++iterator) {
        capture_jobs_.erase(*iterator);
      }
      accepted_request_ids_.erase(accepted_request_ids_.begin(),
                                  accepted_request_ids_.begin() + 256);
    }
    capture_jobs_[command.request_id] = CaptureJobStatus{
        command.request_id, command.registration_id, "queued", "", ""};
    capture_queue_.push_back(std::move(command));
  }
  queue_ready_.notify_one();
  if (error_code != nullptr) error_code->clear();
  return true;
}

bool Cv75Integration::capture_status(const std::string &request_id,
                                     CaptureJobStatus *status) const {
  if (status == nullptr) return false;
  std::lock_guard<std::mutex> lock(queue_mutex_);
  const auto found = capture_jobs_.find(request_id);
  if (found == capture_jobs_.end()) return false;
  *status = found->second;
  return true;
}

bool Cv75Integration::apply_label(const std::string &registration_id,
                                  const std::string &display_name,
                                  std::string *error_code) {
  if (!running_ || !has_prefix(registration_id, "reg_") ||
      display_name.empty() || display_name.size() > 80) {
    if (error_code != nullptr) *error_code = "invalid_label";
    return false;
  }
  if (!platform_.set_visitor_label(registration_id, display_name)) {
    if (error_code != nullptr) *error_code = "label_apply_failed";
    return false;
  }
  if (error_code != nullptr) error_code->clear();
  publish_label_state(registration_id, "active");
  return true;
}

void Cv75Integration::clear_label(const std::string &registration_id) {
  if (has_prefix(registration_id, "reg_")) {
    platform_.clear_visitor_label(registration_id);
    publish_label_state(registration_id, "cleared");
  }
}

bool Cv75Integration::set_audio_uplink(
    const std::string &conversation_id, bool enabled,
    std::int64_t expires_at_ms, std::string *error_code) {
  auto reject = [&](const char *code) {
    if (error_code != nullptr) *error_code = code;
    return false;
  };
  if (!running_ || !has_prefix(conversation_id, "conv_")) {
    return reject("invalid_conversation");
  }
  const std::int64_t now = wall_clock_ms();
  if (enabled && (expires_at_ms <= now || expires_at_ms > now + 3600000)) {
    return reject("invalid_audio_uplink_expiry");
  }

  {
    std::lock_guard<std::mutex> lock(conversation_mutex_);
    conversation_id_ = conversation_id;
  }
  audio_uplink_expires_at_ms_ = enabled ? expires_at_ms : 0;
  audio_uplink_enabled_ = enabled;
  if (!enabled) {
    {
      std::lock_guard<std::mutex> lock(media_mutex_);
      audio_frames_gated_.fetch_add(audio_queue_.size());
      audio_queue_.clear();
    }
    // The gate is already closed before taking this lock. A callback which
    // began earlier either finishes first and is cleared by reset_speaker(),
    // or observes the closed gate after this reset completes.
    std::lock_guard<std::mutex> lock(speaker_mutex_);
    platform_.reset_speaker();
  }
  audio_gate_ready_.notify_all();

  std::ostringstream message;
  message << "{\"schema_version\":1,\"type\":\"conversation.state\","
          << "\"conversation_id\":\"" << json_escape(conversation_id)
          << "\",\"state\":\"" << (enabled ? "active" : "stopped")
          << "\",\"audio_uplink\":" << (enabled ? "true" : "false")
          << '}';
  enqueue_rtm_state(message.str());
  if (error_code != nullptr) error_code->clear();
  return true;
}

AudioUplinkStatus Cv75Integration::audio_uplink_status() const {
  AudioUplinkStatus result;
  result.enabled = audio_uplink_open();
  result.expires_at_ms = audio_uplink_expires_at_ms_.load();
  {
    std::lock_guard<std::mutex> lock(conversation_mutex_);
    result.conversation_id = conversation_id_;
  }
  return result;
}

DeviceHealth Cv75Integration::health() const {
  DeviceHealth result = platform_.health();
  result.rtc_joined = rtc_started_;
  result.rtm_ready = transport_.rtm_ready();
  result.audio_uplink_enabled = audio_uplink_open();
  {
    std::lock_guard<std::mutex> lock(queue_mutex_);
    result.capture_queue_depth = capture_queue_.size();
  }
  {
    std::lock_guard<std::mutex> lock(media_mutex_);
    result.video_queue_depth = video_queue_.size();
    result.audio_queue_depth = audio_queue_.size();
    result.video_frames_dropped = video_frames_dropped_;
    result.audio_frames_dropped = audio_frames_dropped_;
  }
  result.audio_frames_gated = audio_frames_gated_.load();
  return result;
}

void Cv75Integration::enqueue_h264(const H264AccessUnit &frame) {
  if (!running_ || frame.data == nullptr || frame.size == 0) return;
  QueuedH264 owned;
  owned.data.assign(frame.data, frame.data + frame.size);
  owned.key_frame = frame.key_frame;
  owned.monotonic_timestamp_ms = frame.monotonic_timestamp_ms;
  {
    std::lock_guard<std::mutex> lock(media_mutex_);
    if (video_queue_.size() >= kMaxVideoQueue) {
      const auto delta = std::find_if(
          video_queue_.begin(), video_queue_.end(),
          [](const QueuedH264 &queued) { return !queued.key_frame; });
      if (delta != video_queue_.end()) {
        video_queue_.erase(delta);
      } else {
        video_queue_.pop_front();
      }
      ++video_frames_dropped_;
    }
    video_queue_.push_back(std::move(owned));
  }
  video_ready_.notify_one();
}

void Cv75Integration::enqueue_pcm16(const Pcm16Frame &frame) {
  if (!running_ || frame.data == nullptr || frame.size != 640 ||
      frame.sample_rate_hz != 16000 || frame.channels != 1 ||
      frame.duration_ms != 20) {
    return;
  }
  if (!audio_uplink_open()) {
    ++audio_frames_gated_;
    return;
  }
  QueuedPcm16 owned;
  owned.data.assign(frame.data, frame.data + frame.size);
  owned.monotonic_timestamp_ms = frame.monotonic_timestamp_ms;
  {
    std::lock_guard<std::mutex> lock(media_mutex_);
    if (audio_queue_.size() >= kMaxAudioQueue) {
      audio_queue_.pop_front();
      ++audio_frames_dropped_;
    }
    audio_queue_.push_back(std::move(owned));
  }
  audio_ready_.notify_one();
}

void Cv75Integration::video_send_loop() {
  while (true) {
    QueuedH264 frame;
    {
      std::unique_lock<std::mutex> lock(media_mutex_);
      video_ready_.wait(lock,
                        [&] { return !running_ || !video_queue_.empty(); });
      if (!running_ && video_queue_.empty()) return;
      frame = std::move(video_queue_.front());
      video_queue_.pop_front();
    }
    transport_.send_h264(frame.data.data(), frame.data.size(), frame.key_frame,
                         frame.monotonic_timestamp_ms);
  }
}

void Cv75Integration::audio_send_loop() {
  while (true) {
    QueuedPcm16 frame;
    {
      std::unique_lock<std::mutex> lock(media_mutex_);
      audio_ready_.wait(lock,
                        [&] { return !running_ || !audio_queue_.empty(); });
      if (!running_ && audio_queue_.empty()) return;
      frame = std::move(audio_queue_.front());
      audio_queue_.pop_front();
    }
    if (audio_uplink_open()) {
      transport_.send_pcm16(frame.data.data(), frame.data.size(),
                            frame.monotonic_timestamp_ms);
    } else {
      ++audio_frames_gated_;
    }
  }
}

void Cv75Integration::audio_gate_expiry_loop() {
  while (running_) {
    std::string expired_conversation;
    {
      std::unique_lock<std::mutex> lock(conversation_mutex_);
      audio_gate_ready_.wait_for(lock, std::chrono::milliseconds(100));
      if (!running_) return;
      if (audio_uplink_enabled_.load() &&
          audio_uplink_expires_at_ms_.load() <= wall_clock_ms()) {
        expired_conversation = conversation_id_;
      }
    }
    if (!expired_conversation.empty()) {
      std::string ignored_error;
      set_audio_uplink(expired_conversation, false, 0, &ignored_error);
    }
  }
}

void Cv75Integration::enqueue_rtm_state(std::string message) {
  {
    std::lock_guard<std::mutex> lock(rtm_publish_mutex_);
    if (rtm_publish_queue_.size() >= kMaxRtmPublishQueue) {
      rtm_publish_queue_.pop_front();
    }
    rtm_publish_queue_.push_back(std::move(message));
  }
  rtm_publish_ready_.notify_one();
}

void Cv75Integration::rtm_publish_loop() {
  while (true) {
    std::string message;
    {
      std::unique_lock<std::mutex> lock(rtm_publish_mutex_);
      rtm_publish_ready_.wait(
          lock, [&] { return !running_ || !rtm_publish_queue_.empty(); });
      if (!running_ && rtm_publish_queue_.empty()) return;
      message = std::move(rtm_publish_queue_.front());
      rtm_publish_queue_.pop_front();
    }
    transport_.publish_rtm(message);
  }
}

bool Cv75Integration::audio_uplink_open() const {
  if (!audio_uplink_enabled_.load()) return false;
  const std::int64_t expires_at_ms = audio_uplink_expires_at_ms_.load();
  return expires_at_ms > wall_clock_ms();
}

void Cv75Integration::on_convoai_pcm(std::uint32_t,
                                     const std::uint8_t *data,
                                     std::size_t size, int sample_rate_hz,
                                     int channels, int duration_ms) {
  if (data == nullptr || size == 0) return;
  std::lock_guard<std::mutex> lock(speaker_mutex_);
  if (running_ && audio_uplink_open()) {
    platform_.enqueue_speaker_pcm(data, size, sample_rate_hz, channels,
                                  duration_ms);
  }
}

void Cv75Integration::on_target_bitrate(std::uint32_t target_bps) {
  if (running_) platform_.enqueue_encoder_bitrate(target_bps);
}

void Cv75Integration::on_key_frame_requested(std::uint32_t) {
  if (running_) platform_.enqueue_force_idr();
}

void Cv75Integration::on_token_will_expire() {
  if (!running_) return;
  {
    std::lock_guard<std::mutex> lock(token_mutex_);
    token_renewal_requested_ = true;
  }
  token_ready_.notify_one();
}

void Cv75Integration::on_rtm_message(const char *, const char *,
                                     const char *custom_type,
                                     const std::uint8_t *data,
                                     std::size_t size) {
  if (running_ && data != nullptr && size != 0) {
    platform_.enqueue_rtm_message(
        data, size, custom_type == nullptr ? "" : custom_type);
  }
}

void Cv75Integration::capture_loop() {
  while (true) {
    CaptureCommand command;
    {
      std::unique_lock<std::mutex> lock(queue_mutex_);
      queue_ready_.wait(lock,
                        [&] { return !running_ || !capture_queue_.empty(); });
      if (!running_ && capture_queue_.empty()) return;
      command = std::move(capture_queue_.front());
      capture_queue_.pop_front();
    }

    std::string label_error;
    if (!apply_label(command.registration_id, command.display_name,
                     &label_error)) {
      publish_capture_state(command, "failed", "", "label_apply_failed");
      continue;
    }
    publish_capture_state(command, "capturing");

    std::vector<CapturedJpeg> images;
    bool capture_ok = true;
    for (const auto &item : command.captures) {
      CapturedJpeg image;
      image.capture_id = item.capture_id;
      image.kind = item.kind;
      if (!platform_.capture_jpeg(item.kind, &image) || image.bytes.empty()) {
        capture_ok = false;
        break;
      }
      // The platform may initialize these fields; the command IDs remain the
      // source of truth and cannot be replaced by camera-provided values.
      image.capture_id = item.capture_id;
      image.kind = item.kind;
      images.push_back(std::move(image));
    }
    if (!capture_ok) {
      publish_capture_state(command, "failed", "", "jpeg_capture_failed");
      continue;
    }

    publish_capture_state(command, "uploading");
    std::string visitor_id;
    std::string error_code;
    if (!n1_client_.upload_captures(command, images, &visitor_id,
                                    &error_code)) {
      publish_capture_state(command, "failed", "",
                            error_code.empty() ? "n1_upload_failed"
                                               : error_code);
      continue;
    }
    publish_capture_state(command, "stored", visitor_id);
  }
}

void Cv75Integration::token_renewal_loop() {
  while (true) {
    {
      std::unique_lock<std::mutex> lock(token_mutex_);
      token_ready_.wait(
          lock, [&] { return !running_ || token_renewal_requested_; });
      if (!running_) return;
      token_renewal_requested_ = false;
    }

    std::string token;
    std::string error_code;
    if (!n1_client_.fetch_rtc_token(&token, &error_code) || token.empty()) {
      transport_.publish_rtm(
          "{\"schema_version\":1,\"type\":\"rtc.token\","
          "\"state\":\"renew_failed\"}");
      continue;
    }
    const bool renewed = transport_.renew_token(token);
    // Destroy the returned credential as soon as the SDK has copied it.
    std::fill(token.begin(), token.end(), '\0');
    token.clear();
    transport_.publish_rtm(
        renewed
            ? "{\"schema_version\":1,\"type\":\"rtc.token\","
              "\"state\":\"renewed\"}"
            : "{\"schema_version\":1,\"type\":\"rtc.token\","
              "\"state\":\"renew_failed\"}");
  }
}

void Cv75Integration::publish_capture_state(const CaptureCommand &command,
                                            const char *state,
                                            const std::string &visitor_id,
                                            const std::string &error_code) {
  {
    std::lock_guard<std::mutex> lock(queue_mutex_);
    auto found = capture_jobs_.find(command.request_id);
    if (found != capture_jobs_.end()) {
      found->second.state = state == nullptr ? "" : state;
      found->second.visitor_id = visitor_id;
      found->second.error_code = error_code;
    }
  }
  std::ostringstream message;
  message << "{\"schema_version\":1,\"type\":\"capture.state\","
          << "\"request_id\":\"" << json_escape(command.request_id) << "\","
          << "\"registration_id\":\""
          << json_escape(command.registration_id) << "\","
          << "\"state\":\"" << json_escape(state == nullptr ? "" : state)
          << "\"";
  if (!visitor_id.empty()) {
    message << ",\"visitor_id\":\"" << json_escape(visitor_id) << "\"";
  }
  if (!error_code.empty()) {
    message << ",\"error_code\":\"" << json_escape(error_code) << "\"";
  }
  message << '}';
  transport_.publish_rtm(message.str());
}

void Cv75Integration::publish_label_state(
    const std::string &registration_id, const char *state) {
  std::ostringstream message;
  message << "{\"schema_version\":1,\"type\":\"label.state\","
          << "\"registration_id\":\"" << json_escape(registration_id)
          << "\",\"state\":\""
          << json_escape(state == nullptr ? "" : state) << "\"}";
  transport_.publish_rtm(message.str());
}

}  // namespace ces_vlog::cv75
