#include "ces_vlog/cv75_integration.h"

#include <algorithm>
#include <utility>

namespace ces_vlog::cv75 {
namespace {

bool has_prefix(const std::string &value, const char *prefix) {
  return value.rfind(prefix, 0) == 0;
}

}  // namespace

const char *capture_kind_name(CaptureKind kind) {
  return kind == CaptureKind::kFullBody ? "full_body" : "portrait";
}

Cv75Integration::Cv75Integration(
    Cv75Platform &platform, N1VlogClient &n1_client,
    ConvoAiSessionClient &convoai_client,
    simulator::MediaTransport &video_transport)
    : platform_(platform),
      n1_client_(n1_client),
      convoai_client_(convoai_client),
      video_transport_(video_transport) {
  video_transport_.set_observer(this);
}

Cv75Integration::~Cv75Integration() { stop(); }

bool Cv75Integration::start() {
  if (running_.exchange(true)) return false;
  try {
    video_transport_.start();
    video_rtc_started_ = true;
  } catch (...) {
    running_ = false;
    throw;
  }
  if (!platform_.start(
          [this](const H264AccessUnit &frame) { enqueue_h264(frame); },
          [this](const Pcm16Frame &frame) { enqueue_pcm16(frame); })) {
    running_ = false;
    video_transport_.stop();
    video_rtc_started_ = false;
    return false;
  }
  video_sender_ = std::thread(&Cv75Integration::video_send_loop, this);
  audio_sender_ = std::thread(&Cv75Integration::audio_send_loop, this);
  capture_worker_ = std::thread(&Cv75Integration::capture_loop, this);
  token_renewal_worker_ =
      std::thread(&Cv75Integration::token_renewal_loop, this);
  return true;
}

void Cv75Integration::stop() {
  if (!running_.exchange(false)) return;
  end_active_conversation();
  platform_.stop();
  {
    std::lock_guard<std::mutex> lock(capture_mutex_);
    capture_queue_.clear();
  }
  {
    std::lock_guard<std::mutex> lock(media_mutex_);
    video_queue_.clear();
    audio_queue_.clear();
  }
  capture_ready_.notify_all();
  video_ready_.notify_all();
  audio_ready_.notify_all();
  token_ready_.notify_all();
  if (capture_worker_.joinable()) capture_worker_.join();
  if (video_sender_.joinable()) video_sender_.join();
  if (audio_sender_.joinable()) audio_sender_.join();
  if (token_renewal_worker_.joinable()) token_renewal_worker_.join();
  video_transport_.stop();
  video_rtc_started_ = false;
}

bool Cv75Integration::register_visitor(VisitorRegistration visitor,
                                       std::string *error_code) {
  auto reject = [&](const char *code) {
    if (error_code != nullptr) *error_code = code;
    return false;
  };
  if (!running_) return reject("device_not_ready");
  if (!has_prefix(visitor.registration_id, "reg_") ||
      !has_prefix(visitor.visitor_id, "vis_") ||
      visitor.display_name.empty() || visitor.display_name.size() > 80) {
    return reject("invalid_visitor");
  }
  if (!platform_.set_visitor_label(visitor)) {
    return reject("label_apply_failed");
  }
  {
    std::lock_guard<std::mutex> lock(visitor_mutex_);
    const auto found = visitors_.find(visitor.visitor_id);
    if (found != visitors_.end() &&
        found->second.registration_id != visitor.registration_id) {
      return reject("visitor_conflict");
    }
    visitors_[visitor.visitor_id] = std::move(visitor);
  }
  if (error_code != nullptr) error_code->clear();
  return true;
}

bool Cv75Integration::request_capture(CaptureCommand command,
                                      std::string *error_code) {
  auto reject = [&](const char *code) {
    if (error_code != nullptr) *error_code = code;
    return false;
  };
  if (!running_) return reject("device_not_ready");
  if (!has_prefix(command.registration_id, "reg_") ||
      !has_prefix(command.visitor_id, "vis_") ||
      !has_prefix(command.capture_id, "cap_") || command.revision == 0 ||
      command.result_url.empty()) {
    return reject("invalid_capture_command");
  }
  {
    std::lock_guard<std::mutex> lock(visitor_mutex_);
    const auto found = visitors_.find(command.visitor_id);
    if (found == visitors_.end() ||
        found->second.registration_id != command.registration_id) {
      return reject("visitor_not_registered");
    }
  }
  {
    std::lock_guard<std::mutex> lock(capture_mutex_);
    if (capture_queue_.size() >= kMaxCaptureQueue) {
      return reject("capture_queue_full");
    }
    if (capture_jobs_.find(command.capture_id) != capture_jobs_.end()) {
      return reject("duplicate_capture_id");
    }
    capture_jobs_[command.capture_id] =
        CaptureJobStatus{command.capture_id, "queued", {}, ""};
    capture_queue_.push_back(std::move(command));
  }
  capture_ready_.notify_one();
  if (error_code != nullptr) error_code->clear();
  return true;
}

bool Cv75Integration::capture_status(const std::string &capture_id,
                                     CaptureJobStatus *status) const {
  if (status == nullptr) return false;
  std::lock_guard<std::mutex> lock(capture_mutex_);
  const auto found = capture_jobs_.find(capture_id);
  if (found == capture_jobs_.end()) return false;
  *status = found->second;
  return true;
}

bool Cv75Integration::start_conversation(const std::string &registration_id,
                                         const std::string &visitor_id,
                                         ConversationState *state,
                                         std::string *error_code) {
  auto reject = [&](const char *code) {
    if (error_code != nullptr) *error_code = code;
    return false;
  };
  if (!running_ || state == nullptr) return reject("device_not_ready");
  VisitorRegistration visitor;
  {
    std::lock_guard<std::mutex> lock(visitor_mutex_);
    const auto found = visitors_.find(visitor_id);
    if (found == visitors_.end() ||
        found->second.registration_id != registration_id) {
      return reject("visitor_not_registered");
    }
    visitor = found->second;
  }
  std::lock_guard<std::mutex> lock(conversation_mutex_);
  if (!active_conversation_id_.empty()) {
    const auto &active = conversations_.at(active_conversation_id_);
    if (active.visitor_id == visitor_id) {
      *state = active;
      if (error_code != nullptr) error_code->clear();
      return true;
    }
    return reject("conversation_active");
  }

  ConversationState created;
  std::string upstream_error;
  if (!convoai_client_.start(visitor, &created, &upstream_error)) {
    return reject(upstream_error.empty() ? "convoai_start_failed"
                                         : upstream_error.c_str());
  }
  if (!has_prefix(created.conversation_id, "conv_") ||
      created.rtc_channel.empty() || created.agent_id.empty() ||
      created.cv75_uid == 0 || created.bot_uid == 0) {
    convoai_client_.stop(created, &upstream_error);
    return reject("invalid_conversation_state");
  }
  created.registration_id = registration_id;
  created.visitor_id = visitor_id;
  created.state = "active";
  conversations_[created.conversation_id] = created;
  active_conversation_id_ = created.conversation_id;
  *state = created;
  if (error_code != nullptr) error_code->clear();
  return true;
}

bool Cv75Integration::stop_conversation(const std::string &conversation_id,
                                        ConversationState *state,
                                        std::string *error_code) {
  auto reject = [&](const char *code) {
    if (error_code != nullptr) *error_code = code;
    return false;
  };
  if (state == nullptr || !has_prefix(conversation_id, "conv_")) {
    return reject("invalid_conversation_id");
  }
  ConversationState stopping;
  {
    std::lock_guard<std::mutex> lock(conversation_mutex_);
    const auto found = conversations_.find(conversation_id);
    if (found == conversations_.end()) return reject("conversation_not_found");
    if (found->second.state == "ended") {
      *state = found->second;
      if (error_code != nullptr) error_code->clear();
      return true;
    }
    if (active_conversation_id_ != conversation_id) {
      return reject("conversation_not_active");
    }
    stopping = found->second;
    found->second.state = "stopping";
    active_conversation_id_.clear();
  }
  {
    std::lock_guard<std::mutex> lock(media_mutex_);
    audio_frames_gated_.fetch_add(audio_queue_.size());
    audio_queue_.clear();
  }
  {
    std::lock_guard<std::mutex> lock(speaker_mutex_);
    platform_.reset_speaker();
  }
  std::string upstream_error;
  const bool stopped = convoai_client_.stop(stopping, &upstream_error);
  {
    std::lock_guard<std::mutex> lock(conversation_mutex_);
    auto &saved = conversations_.at(conversation_id);
    saved.state = stopped ? "ended" : "stop_failed";
    saved.speaker_reset = true;
    saved.audio_queues_cleared = true;
    *state = saved;
  }
  if (!stopped) {
    return reject(upstream_error.empty() ? "convoai_stop_failed"
                                         : upstream_error.c_str());
  }
  if (error_code != nullptr) error_code->clear();
  return true;
}

bool Cv75Integration::conversation_state(const std::string &conversation_id,
                                         ConversationState *state) const {
  if (state == nullptr) return false;
  std::lock_guard<std::mutex> lock(conversation_mutex_);
  const auto found = conversations_.find(conversation_id);
  if (found == conversations_.end()) return false;
  *state = found->second;
  return true;
}

DeviceHealth Cv75Integration::health() const {
  DeviceHealth result = platform_.health();
  result.video_rtc_joined = video_rtc_started_;
  {
    std::lock_guard<std::mutex> lock(capture_mutex_);
    result.capture_queue_depth = capture_queue_.size();
  }
  {
    std::lock_guard<std::mutex> lock(media_mutex_);
    result.video_queue_depth = video_queue_.size();
    result.audio_queue_depth = audio_queue_.size();
    result.video_frames_dropped = video_frames_dropped_;
    result.audio_frames_dropped = audio_frames_dropped_;
  }
  {
    std::lock_guard<std::mutex> lock(conversation_mutex_);
    result.conversation_active = !active_conversation_id_.empty();
  }
  result.audio_frames_gated = audio_frames_gated_;
  return result;
}

void Cv75Integration::enqueue_h264(const H264AccessUnit &frame) {
  if (!running_ || frame.data == nullptr || frame.size == 0) return;
  QueuedH264 copy;
  copy.data.assign(frame.data, frame.data + frame.size);
  copy.key_frame = frame.key_frame;
  copy.monotonic_timestamp_ms = frame.monotonic_timestamp_ms;
  {
    std::lock_guard<std::mutex> lock(media_mutex_);
    if (video_queue_.size() >= kMaxVideoQueue) {
      const auto delta = std::find_if(
          video_queue_.begin(), video_queue_.end(),
          [](const QueuedH264 &queued) { return !queued.key_frame; });
      if (delta == video_queue_.end()) {
        video_queue_.pop_front();
      } else {
        video_queue_.erase(delta);
      }
      ++video_frames_dropped_;
    }
    video_queue_.push_back(std::move(copy));
  }
  video_ready_.notify_one();
}

void Cv75Integration::enqueue_pcm16(const Pcm16Frame &frame) {
  if (!running_ || frame.data == nullptr || frame.size != 640 ||
      frame.sample_rate_hz != 16000 || frame.channels != 1 ||
      frame.duration_ms != 20) {
    return;
  }
  {
    std::lock_guard<std::mutex> lock(conversation_mutex_);
    if (active_conversation_id_.empty()) {
      ++audio_frames_gated_;
      return;
    }
  }
  QueuedPcm16 copy;
  copy.data.assign(frame.data, frame.data + frame.size);
  copy.monotonic_timestamp_ms = frame.monotonic_timestamp_ms;
  copy.sample_rate_hz = frame.sample_rate_hz;
  copy.channels = frame.channels;
  copy.duration_ms = frame.duration_ms;
  {
    std::lock_guard<std::mutex> lock(media_mutex_);
    if (audio_queue_.size() >= kMaxAudioQueue) {
      audio_queue_.pop_front();
      ++audio_frames_dropped_;
    }
    audio_queue_.push_back(std::move(copy));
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
    video_transport_.send_h264(frame.data.data(), frame.data.size(),
                               frame.key_frame,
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
    Pcm16Frame view{frame.data.data(), frame.data.size(),
                    frame.monotonic_timestamp_ms, frame.sample_rate_hz,
                    frame.channels, frame.duration_ms};
    if (!convoai_client_.send_pcm16(view)) ++audio_frames_dropped_;
  }
}

void Cv75Integration::capture_loop() {
  while (true) {
    CaptureCommand command;
    {
      std::unique_lock<std::mutex> lock(capture_mutex_);
      capture_ready_.wait(
          lock, [&] { return !running_ || !capture_queue_.empty(); });
      if (!running_ && capture_queue_.empty()) return;
      command = std::move(capture_queue_.front());
      capture_queue_.pop_front();
      capture_jobs_.at(command.capture_id).state = "capturing";
    }

    CapturedJpeg image;
    CaptureQuality quality;
    const bool captured = platform_.capture_jpeg(command.kind, &image, &quality);
    if (!captured) {
      quality.accepted = false;
      if (quality.reasons.empty()) quality.reasons.push_back("camera_error");
    } else if (quality.accepted && image.bytes.empty()) {
      quality.accepted = false;
      quality.reasons = {"empty_jpeg"};
    }
    if (!quality.accepted && quality.reasons.empty()) {
      quality.reasons.push_back("quality_rejected");
    }

    std::string error_code;
    const CapturedJpeg *upload = quality.accepted ? &image : nullptr;
    const bool delivered = n1_client_.post_capture_result(
        command, upload, quality, &error_code);
    {
      std::lock_guard<std::mutex> lock(capture_mutex_);
      auto &job = capture_jobs_.at(command.capture_id);
      job.quality = quality;
      if (!delivered) {
        job.state = "failed";
        job.error_code = error_code.empty() ? "n1_callback_failed" : error_code;
      } else {
        job.state = quality.accepted ? "stored" : "rejected";
        job.error_code.clear();
      }
    }
  }
}

void Cv75Integration::on_convoai_pcm(std::uint32_t remote_uid,
                                     const std::uint8_t *data,
                                     std::size_t size, int sample_rate_hz,
                                     int channels, int duration_ms) {
  if (data == nullptr || size == 0) return;
  {
    std::lock_guard<std::mutex> lock(conversation_mutex_);
    if (active_conversation_id_.empty() ||
        conversations_.at(active_conversation_id_).bot_uid != remote_uid) {
      return;
    }
  }
  std::lock_guard<std::mutex> lock(speaker_mutex_);
  platform_.enqueue_speaker_pcm(data, size, sample_rate_hz, channels,
                                duration_ms);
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
    if (!n1_client_.fetch_video_rtc_token(&token, &error_code) ||
        token.empty()) {
      continue;
    }
    video_transport_.renew_token(token);
    std::fill(token.begin(), token.end(), '\0');
    token.clear();
  }
}

void Cv75Integration::end_active_conversation() {
  std::string conversation_id;
  {
    std::lock_guard<std::mutex> lock(conversation_mutex_);
    conversation_id = active_conversation_id_;
  }
  if (conversation_id.empty()) {
    std::lock_guard<std::mutex> lock(speaker_mutex_);
    platform_.reset_speaker();
    return;
  }
  ConversationState ignored;
  std::string error_code;
  stop_conversation(conversation_id, &ignored, &error_code);
}

}  // namespace ces_vlog::cv75
