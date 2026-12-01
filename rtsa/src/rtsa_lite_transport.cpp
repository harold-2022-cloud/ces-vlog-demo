#include "simulator/transport.h"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <fstream>
#include <limits>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <string>

#include "agora_rtc_api.h"

namespace simulator {
namespace {

class RtsaLiteTransport;
std::atomic<RtsaLiteTransport *> g_active_transport{nullptr};

class RtsaLiteTransport final : public MediaTransport {
 public:
  RtsaLiteTransport(TransportConfig config, JsonlLogger &logger)
      : config_(std::move(config)), logger_(logger),
        received_audio_(config_.received_pcm_path,
                        std::ios::binary | std::ios::trunc) {
    if (!received_audio_) {
      throw std::runtime_error("cannot open received PCM evidence file: " +
                               config_.received_pcm_path);
    }
  }

  ~RtsaLiteTransport() override { stop(); }

  const char *name() const override { return "agora_rtsa_lite_1.10.1"; }

  void set_observer(MediaTransportObserver *observer) override {
    if (started_) {
      throw std::runtime_error("set_observer must be called before RTSA start");
    }
    config_.observer = observer;
  }

  void start() override {
    if (started_) throw std::runtime_error("RTSA-Lite transport already started");
    started_ = true;
    RtsaLiteTransport *expected = nullptr;
    if (!g_active_transport.compare_exchange_strong(expected, this)) {
      throw std::runtime_error("RTSA-Lite supports one active SDK instance per process");
    }

    std::size_t consumed = 0;
    const unsigned long parsed_uid = std::stoul(config_.uid, &consumed);
    if (consumed != config_.uid.size() || parsed_uid == 0 ||
        parsed_uid > std::numeric_limits<std::uint32_t>::max()) {
      throw std::runtime_error("RTSA-Lite RTC UID must be between 1 and 4294967295");
    }
    local_uid_ = static_cast<std::uint32_t>(parsed_uid);

    agora_rtc_event_handler_t handler{};
    handler.on_error = &on_error;
    handler.on_join_channel_success = &on_join_channel_success;
    handler.on_reconnecting = &on_reconnecting;
    handler.on_connection_lost = &on_connection_lost;
    handler.on_rejoin_channel_success = &on_rejoin_channel_success;
    handler.on_license_validation_failure = &on_license_failure;
    handler.on_token_privilege_will_expire = &on_token_will_expire;
    handler.on_user_joined = &on_user_joined;
    handler.on_user_offline = &on_user_offline;
    handler.on_audio_data = &on_audio_data;
    handler.on_target_bitrate_changed = &on_target_bitrate_changed;
    handler.on_key_frame_gen_req = &on_key_frame_gen_req;
    handler.on_rtc_stats = &on_rtc_stats;

    rtc_service_option_t service_options{};
    service_options.area_code = AREA_CODE_GLOB;
    service_options.log_cfg.log_path = config_.sdk_log_path.c_str();
    service_options.log_cfg.log_level = RTC_LOG_INFO;
    service_options.use_string_uid = false;
    std::snprintf(service_options.product_id, sizeof(service_options.product_id),
                  "%s", "ces-vlog-file-simulator");

    check(agora_rtc_init(config_.app_id.c_str(), &handler, &service_options),
          "agora_rtc_init");
    initialized_ = true;
    agora_rtc_config_log(8 * 1024 * 1024, 3);
    logger_.event("rtsa_initialized",
                  {{"version", agora_rtc_get_version() == nullptr
                                   ? "unknown"
                                   : agora_rtc_get_version()}});

    check(agora_rtc_create_connection(&connection_id_),
          "agora_rtc_create_connection");
    connection_created_ = true;
    check(agora_rtc_set_bwe_param(connection_id_, 300000, 8000000, 4000000),
          "agora_rtc_set_bwe_param");

    rtc_channel_options_t channel_options{};
    channel_options.auto_subscribe_audio = true;
    channel_options.auto_subscribe_video = false;
    channel_options.enable_audio_jitter_buffer = true;
    channel_options.enable_audio_mixer = false;
    channel_options.enable_audio_decode = true;
    channel_options.audio_codec_opt.audio_codec_type = AUDIO_CODEC_TYPE_OPUS;
    channel_options.audio_codec_opt.pcm_sample_rate = 16000;
    channel_options.audio_codec_opt.pcm_channel_num = 1;
    channel_options.audio_codec_opt.pcm_duration = 20;

    const char *rtc_token = config_.token.empty() ? nullptr : config_.token.c_str();
    check(agora_rtc_join_channel(connection_id_, config_.channel.c_str(),
                                 local_uid_, rtc_token, &channel_options),
          "agora_rtc_join_channel");
    join_requested_ = true;

    if (config_.enable_rtm) {
      agora_rtm_handler_t rtm_handler{};
      rtm_handler.on_rtm_event = &on_rtm_event;
      rtm_handler.on_rtm_data = &on_rtm_data;
      rtm_handler.on_rtm_send_data_result = &on_rtm_send_result;
      rtm_handler.on_rtm_subscribe_result = &on_rtm_subscribe_result;
      rtm_handler.on_rtm_subscribe_data = &on_rtm_subscribe_data;
      rtm_handler.on_rtm_publish_result = &on_rtm_publish_result;
      const char *rtm_token =
          config_.rtm_token.empty() ? nullptr : config_.rtm_token.c_str();
      check(agora_rtm_login(config_.rtm_uid.c_str(), rtm_token, &rtm_handler),
            "agora_rtm_login");
      rtm_login_requested_ = true;
    }

    if (!wait_until([&] { return joined_.load() || fatal_error_.load(); },
                    std::chrono::seconds(15)) ||
        !joined_) {
      throw std::runtime_error("RTSA-Lite did not join RTC within 15 seconds");
    }
    logger_.event("rtsa_tracks_ready",
                  {{"audio", "pcm_s16le_16k_mono"},
                   {"video", "h264_annexb"}});

    if (config_.enable_rtm) {
      if (!wait_until(
              [&] { return rtm_logged_in_.load() || fatal_error_.load(); },
              std::chrono::seconds(15)) ||
          !rtm_logged_in_) {
        throw std::runtime_error("RTSA-Lite did not log in to RTM within 15 seconds");
      }
      check(agora_rtm_subscribe(config_.rtm_channel.c_str()),
            "agora_rtm_subscribe");
      rtm_subscribe_requested_ = true;
      if (!wait_until(
              [&] { return rtm_subscribed_.load() || fatal_error_.load(); },
              std::chrono::seconds(10)) ||
          !rtm_subscribed_) {
        throw std::runtime_error(
            "RTSA-Lite did not subscribe to the RTM channel within 10 seconds");
      }
    }
  }

  bool send_h264(const std::uint8_t *data, std::size_t size, bool key_frame,
                 std::int64_t timestamp_ms) override {
    (void)timestamp_ms;
    if (!joined_) return false;
    video_frame_info_t info{};
    info.data_type = VIDEO_DATA_TYPE_H264;
    info.stream_type = VIDEO_STREAM_HIGH;
    info.frame_type = key_frame ? VIDEO_FRAME_KEY : VIDEO_FRAME_DELTA;
    info.frame_rate = static_cast<video_frame_rate_e>(config_.fps);
    const int result =
        agora_rtc_send_video_data(connection_id_, data, size, &info);
    if (result < 0) log_api_failure("agora_rtc_send_video_data", result);
    return result == 0;
  }

  bool send_pcm16(const std::uint8_t *data, std::size_t size,
                  std::int64_t timestamp_ms) override {
    (void)timestamp_ms;
    if (!joined_) return false;
    audio_frame_info_t info{};
    info.data_type = AUDIO_DATA_TYPE_PCM;
    const int result =
        agora_rtc_send_audio_data(connection_id_, data, size, &info);
    if (result < 0) log_api_failure("agora_rtc_send_audio_data", result);
    return result == 0;
  }

  std::uint64_t received_audio_bytes() const override {
    return received_audio_bytes_.load();
  }

  bool rtm_ready() const override {
    return rtm_logged_in_ && rtm_subscribed_;
  }

  bool publish_rtm(const std::string &message) override {
    if (!rtm_ready() || message.size() > AGORA_RTM_DATA_MAX_LEN) return false;
    const std::uint32_t message_id = next_rtm_message_id_.fetch_add(1);
    {
      std::lock_guard<std::mutex> lock(state_mutex_);
      waiting_publish_message_id_ = message_id;
      publish_result_seen_ = false;
      publish_result_state_ = RTM_MSG_STATE_INIT;
    }
    const int result = agora_rtm_publish(
        config_.rtm_channel.c_str(), message.data(), message.size(), message_id,
        RTM_MESSAGE_TYPE_STRING, "ces-vlog-status");
    if (result < 0) {
      log_api_failure("agora_rtm_publish", result);
      return false;
    }
    const bool callback_seen = wait_until(
        [&] {
          std::lock_guard<std::mutex> lock(state_mutex_);
          return publish_result_seen_;
        },
        std::chrono::seconds(10));
    std::lock_guard<std::mutex> lock(state_mutex_);
    return callback_seen && publish_result_seen_ &&
           publish_result_state_ == RTM_MSG_STATE_RECEIVED;
  }

  bool renew_token(const std::string &token) override {
    if (!joined_ || token.empty()) return false;
    const int result = agora_rtc_renew_token(connection_id_, token.c_str());
    if (result < 0) {
      log_api_failure("agora_rtc_renew_token", result);
      return false;
    }
    logger_.event("rtsa_token_renewed");
    return true;
  }

  void stop() override {
    if (stopped_.exchange(true)) return;
    const bool had_sdk = initialized_ || connection_created_ || join_requested_ ||
                         rtm_login_requested_;
    if (rtm_subscribe_requested_) {
      agora_rtm_unsubscribe(config_.rtm_channel.c_str());
      rtm_subscribe_requested_ = false;
    }
    if (rtm_login_requested_) {
      agora_rtm_logout();
      rtm_login_requested_ = false;
    }
    if (join_requested_) {
      agora_rtc_leave_channel(connection_id_);
      join_requested_ = false;
    }
    if (connection_created_) {
      agora_rtc_destroy_connection(connection_id_);
      connection_created_ = false;
    }
    if (initialized_) {
      agora_rtc_fini();
      initialized_ = false;
    }
    RtsaLiteTransport *expected = this;
    g_active_transport.compare_exchange_strong(expected, nullptr);
    if (had_sdk) {
      logger_.event(
          "rtsa_transport_stopped",
          {{"received_audio_bytes", std::to_string(received_audio_bytes())},
           {"received_rtm_messages",
            std::to_string(received_rtm_messages_.load())}});
    }
  }

  void handle_error(connection_id_t connection_id, int code,
                    const char *message) {
    logger_.event("rtsa_error",
                  {{"connection_id", std::to_string(connection_id)},
                   {"code", std::to_string(code)},
                   {"error", agora_rtc_err_2_str(code) == nullptr
                                 ? "unknown"
                                 : agora_rtc_err_2_str(code)},
                   {"message", message == nullptr ? "" : message}});
    if (code != ERR_VIDEO_SEND_OVER_BANDWIDTH_LIMIT) {
      fatal_error_ = true;
      state_condition_.notify_all();
    }
  }

  void handle_join(connection_id_t connection_id, std::uint32_t uid,
                   int elapsed_ms, bool rejoin) {
    joined_ = true;
    logger_.event(rejoin ? "rtsa_rejoined" : "rtsa_joined",
                  {{"connection_id", std::to_string(connection_id)},
                   {"uid", std::to_string(uid)},
                   {"elapsed_ms", std::to_string(elapsed_ms)}});
    state_condition_.notify_all();
  }

  void handle_audio(connection_id_t connection_id, std::uint32_t uid,
                    const void *data, std::size_t size,
                    const audio_frame_info_t *info) {
    const int data_type = info == nullptr ? -1 : static_cast<int>(info->data_type);
    if (data_type != AUDIO_DATA_TYPE_PCM) {
      if (!unexpected_audio_type_logged_.exchange(true)) {
        logger_.event("convoai_audio_unexpected_type",
                      {{"data_type", std::to_string(data_type)}});
      }
      return;
    }
    if (data != nullptr && size != 0) {
      // CV75 mode must return from the SDK callback immediately. The observer
      // copies into a bounded speaker queue. Evidence file I/O remains only
      // for the standalone file simulator, where no observer is configured.
      if (config_.observer != nullptr) {
        config_.observer->on_convoai_pcm(
            uid, static_cast<const std::uint8_t *>(data), size, 16000, 1, 20);
      } else {
        std::lock_guard<std::mutex> lock(audio_mutex_);
        received_audio_.write(static_cast<const char *>(data),
                              static_cast<std::streamsize>(size));
        received_audio_.flush();
      }
      const auto previous = received_audio_bytes_.fetch_add(size);
      if (previous == 0) {
        logger_.event("convoai_audio_first_frame",
                      {{"backend", name()},
                       {"connection_id", std::to_string(connection_id)},
                       {"uid", std::to_string(uid)},
                       {"data_type", "pcm"}});
      }
    }
  }

  void handle_rtm_event(const char *uid, rtm_event_type_e event_type,
                        rtm_err_code_e error) {
    logger_.event("rtsa_rtm_event",
                  {{"uid", uid == nullptr ? "" : uid},
                   {"event_type", std::to_string(event_type)},
                   {"error", std::to_string(error)}});
    if (event_type == RTM_EVENT_TYPE_LOGIN && error == ERR_RTM_OK) {
      rtm_logged_in_ = true;
    } else if (event_type == RTM_EVENT_TYPE_KICKOFF ||
               event_type == RTM_EVENT_TYPE_EXIT || error != ERR_RTM_OK) {
      rtm_logged_in_ = false;
      if (error != ERR_RTM_OK) fatal_error_ = true;
    }
    state_condition_.notify_all();
  }

  void handle_rtm_subscribe(const char *channel, rtm_err_code_e error) {
    rtm_subscribed_ = error == ERR_RTM_OK;
    logger_.event("rtsa_rtm_subscribe_result",
                  {{"channel", channel == nullptr ? "" : channel},
                   {"error", std::to_string(error)}});
    if (error != ERR_RTM_OK) fatal_error_ = true;
    state_condition_.notify_all();
  }

  void handle_rtm_publish(const char *channel, std::uint32_t message_id,
                          rtm_msg_state_e state) {
    logger_.event("rtsa_rtm_publish_result",
                  {{"channel", channel == nullptr ? "" : channel},
                   {"message_id", std::to_string(message_id)},
                   {"state", std::to_string(state)}});
    {
      std::lock_guard<std::mutex> lock(state_mutex_);
      if (message_id == waiting_publish_message_id_) {
        publish_result_state_ = state;
        publish_result_seen_ = true;
      }
    }
    state_condition_.notify_all();
  }

  void handle_rtm_data(const char *source, const void *message,
                       std::size_t size, rtm_message_type_e type,
                       const char *custom_type, const char *channel) {
    ++received_rtm_messages_;
    logger_.event("rtsa_rtm_data",
                  {{"source", source == nullptr ? "" : source},
                   {"channel", channel == nullptr ? "" : channel},
                   {"bytes", std::to_string(size)},
                   {"message_type", std::to_string(type)},
                   {"custom_type", custom_type == nullptr ? "" : custom_type}});
    // CV75 PORTING POINT: payload is deliberately omitted from logs. The
    // observer may enqueue it for schema validation on an application thread.
    if (config_.observer != nullptr && message != nullptr && size != 0) {
      config_.observer->on_rtm_message(
          source == nullptr ? "" : source, channel == nullptr ? "" : channel,
          custom_type == nullptr ? "" : custom_type,
          static_cast<const std::uint8_t *>(message), size);
    }
  }

 private:
  template <typename Predicate>
  bool wait_until(Predicate predicate, std::chrono::seconds timeout) {
    std::unique_lock<std::mutex> lock(wait_mutex_);
    return state_condition_.wait_for(lock, timeout, predicate);
  }

  void check(int result, const std::string &operation) {
    if (result < 0) {
      const char *error = agora_rtc_err_2_str(result);
      throw std::runtime_error(operation + " failed: " +
                               std::to_string(result) + "/" +
                               (error == nullptr ? "unknown" : error));
    }
  }

  void log_api_failure(const std::string &operation, int result) {
    logger_.event("rtsa_api_failure",
                  {{"operation", operation},
                   {"code", std::to_string(result)},
                   {"error", agora_rtc_err_2_str(result) == nullptr
                                 ? "unknown"
                                 : agora_rtc_err_2_str(result)}});
  }

  static RtsaLiteTransport *active() { return g_active_transport.load(); }

  static void on_error(connection_id_t connection_id, int code,
                       const char *message) {
    if (auto *self = active()) self->handle_error(connection_id, code, message);
  }
  static void on_join_channel_success(connection_id_t connection_id,
                                      std::uint32_t uid, int elapsed_ms) {
    if (auto *self = active())
      self->handle_join(connection_id, uid, elapsed_ms, false);
  }
  static void on_reconnecting(connection_id_t connection_id) {
    if (auto *self = active()) {
      self->joined_ = false;
      self->logger_.event("rtsa_reconnecting",
                          {{"connection_id", std::to_string(connection_id)}});
    }
  }
  static void on_connection_lost(connection_id_t connection_id) {
    if (auto *self = active()) {
      self->joined_ = false;
      self->logger_.event("rtsa_connection_lost",
                          {{"connection_id", std::to_string(connection_id)}});
    }
  }
  static void on_rejoin_channel_success(connection_id_t connection_id,
                                        std::uint32_t uid, int elapsed_ms) {
    if (auto *self = active())
      self->handle_join(connection_id, uid, elapsed_ms, true);
  }
  static void on_license_failure(connection_id_t connection_id, int reason) {
    if (auto *self = active()) {
      self->fatal_error_ = true;
      self->logger_.event("rtsa_license_failure",
                          {{"connection_id", std::to_string(connection_id)},
                           {"reason", std::to_string(reason)}});
      self->state_condition_.notify_all();
    }
  }
  static void on_token_will_expire(connection_id_t connection_id,
                                   const char *) {
    if (auto *self = active()) {
      self->logger_.event(
          "rtsa_token_will_expire",
          {{"connection_id", std::to_string(connection_id)}});
      if (self->config_.observer != nullptr) {
        self->config_.observer->on_token_will_expire();
      }
    }
  }
  static void on_user_joined(connection_id_t connection_id, std::uint32_t uid,
                             int elapsed_ms) {
    if (auto *self = active())
      self->logger_.event("rtsa_remote_user_joined",
                          {{"connection_id", std::to_string(connection_id)},
                           {"uid", std::to_string(uid)},
                           {"elapsed_ms", std::to_string(elapsed_ms)}});
  }
  static void on_user_offline(connection_id_t connection_id, std::uint32_t uid,
                              int reason) {
    if (auto *self = active())
      self->logger_.event("rtsa_remote_user_left",
                          {{"connection_id", std::to_string(connection_id)},
                           {"uid", std::to_string(uid)},
                           {"reason", std::to_string(reason)}});
  }
  static void on_audio_data(connection_id_t connection_id, std::uint32_t uid,
                            std::uint16_t, const void *data, std::size_t size,
                            const audio_frame_info_t *info) {
    if (auto *self = active())
      self->handle_audio(connection_id, uid, data, size, info);
  }
  static void on_target_bitrate_changed(connection_id_t connection_id,
                                        std::uint32_t target_bps) {
    if (auto *self = active()) {
      self->logger_.event(
          "rtsa_target_bitrate",
          {{"connection_id", std::to_string(connection_id)},
           {"bps", std::to_string(target_bps)}});
      if (self->config_.observer != nullptr) {
        self->config_.observer->on_target_bitrate(target_bps);
      }
    }
  }
  static void on_key_frame_gen_req(connection_id_t connection_id,
                                   std::uint32_t uid,
                                   video_stream_type_e stream_type) {
    if (auto *self = active()) {
      self->logger_.event(
          "rtsa_keyframe_requested",
          {{"connection_id", std::to_string(connection_id)},
           {"uid", std::to_string(uid)},
           {"stream_type", std::to_string(stream_type)}});
      if (self->config_.observer != nullptr) {
        self->config_.observer->on_key_frame_requested(uid);
      }
    }
  }
  static void on_rtc_stats(connection_id_t connection_id, rtc_stats_t stats) {
    if (auto *self = active())
      self->logger_.event(
          "rtsa_rtc_stats",
          {{"connection_id", std::to_string(connection_id)},
           {"tx_audio_kbps", std::to_string(stats.tx_audio_kbitrate)},
           {"tx_video_kbps", std::to_string(stats.tx_video_kbitrate)},
           {"rx_audio_kbps", std::to_string(stats.rx_audio_kbitrate)},
           {"rtt_ms", std::to_string(stats.lastmile_delay)}});
  }
  static void on_rtm_event(const char *uid, rtm_event_type_e event_type,
                           rtm_err_code_e error) {
    if (auto *self = active()) self->handle_rtm_event(uid, event_type, error);
  }
  static void on_rtm_data(const char *uid, const void *message,
                          std::size_t size, rtm_message_type_e type,
                          const char *custom_type) {
    if (auto *self = active())
      self->handle_rtm_data(uid, message, size, type, custom_type, nullptr);
  }
  static void on_rtm_send_result(const char *uid, std::uint32_t message_id,
                                 rtm_msg_state_e state) {
    if (auto *self = active())
      self->logger_.event("rtsa_rtm_send_result",
                          {{"uid", uid == nullptr ? "" : uid},
                           {"message_id", std::to_string(message_id)},
                           {"state", std::to_string(state)}});
  }
  static void on_rtm_subscribe_result(const char *channel,
                                      rtm_err_code_e error) {
    if (auto *self = active()) self->handle_rtm_subscribe(channel, error);
  }
  static void on_rtm_subscribe_data(const char *channel, const char *uid,
                                    const void *message, std::size_t size,
                                    rtm_message_type_e type,
                                    const char *custom_type) {
    if (auto *self = active())
      self->handle_rtm_data(uid, message, size, type, custom_type, channel);
  }
  static void on_rtm_publish_result(const char *channel,
                                    std::uint32_t message_id,
                                    rtm_msg_state_e state) {
    if (auto *self = active())
      self->handle_rtm_publish(channel, message_id, state);
  }

  TransportConfig config_;
  JsonlLogger &logger_;
  std::ofstream received_audio_;
  std::mutex audio_mutex_;
  std::mutex wait_mutex_;
  std::mutex state_mutex_;
  std::condition_variable state_condition_;
  connection_id_t connection_id_{CONNECTION_ID_INVALID};
  std::uint32_t local_uid_{0};
  std::atomic<std::uint64_t> received_audio_bytes_{0};
  std::atomic<std::uint64_t> received_rtm_messages_{0};
  std::atomic<std::uint32_t> next_rtm_message_id_{1};
  std::atomic<bool> joined_{false};
  std::atomic<bool> fatal_error_{false};
  std::atomic<bool> rtm_logged_in_{false};
  std::atomic<bool> rtm_subscribed_{false};
  std::atomic<bool> unexpected_audio_type_logged_{false};
  std::atomic<bool> stopped_{false};
  std::uint32_t waiting_publish_message_id_{0};
  rtm_msg_state_e publish_result_state_{RTM_MSG_STATE_INIT};
  bool publish_result_seen_{false};
  bool started_{false};
  bool initialized_{false};
  bool connection_created_{false};
  bool join_requested_{false};
  bool rtm_login_requested_{false};
  bool rtm_subscribe_requested_{false};
};

}  // namespace

std::unique_ptr<MediaTransport> create_media_transport(
    const TransportConfig &config, JsonlLogger &logger) {
  return std::make_unique<RtsaLiteTransport>(config, logger);
}

}  // namespace simulator
