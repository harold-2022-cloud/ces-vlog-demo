#include "simulator/transport.h"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <fstream>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <string>

#include "AgoraBase.h"
#include "AgoraMediaBase.h"
#include "IAgoraService.h"
#include "NGIAgoraAudioTrack.h"
#include "NGIAgoraLocalUser.h"
#include "NGIAgoraMediaNode.h"
#include "NGIAgoraMediaNodeFactory.h"
#include "NGIAgoraRtcConnection.h"
#include "NGIAgoraVideoTrack.h"

namespace simulator {
namespace {

class ConnectionObserver final : public agora::rtc::IRtcConnectionObserver {
 public:
  explicit ConnectionObserver(JsonlLogger &logger) : logger_(logger) {}

  bool wait_connected(std::chrono::seconds timeout) {
    std::unique_lock<std::mutex> lock(mutex_);
    return condition_.wait_for(lock, timeout, [&] { return connected_ || failed_; }) && connected_;
  }

  void onConnected(const agora::rtc::TConnectionInfo &,
                   agora::rtc::CONNECTION_CHANGED_REASON_TYPE reason) override {
    {
      std::lock_guard<std::mutex> lock(mutex_);
      connected_ = true;
    }
    logger_.event("rtc_connected", {{"reason", std::to_string(reason)}});
    condition_.notify_all();
  }
  void onDisconnected(const agora::rtc::TConnectionInfo &,
                      agora::rtc::CONNECTION_CHANGED_REASON_TYPE reason) override {
    logger_.event("rtc_disconnected", {{"reason", std::to_string(reason)}});
  }
  void onConnecting(const agora::rtc::TConnectionInfo &,
                    agora::rtc::CONNECTION_CHANGED_REASON_TYPE reason) override {
    logger_.event("rtc_connecting", {{"reason", std::to_string(reason)}});
  }
  void onReconnecting(const agora::rtc::TConnectionInfo &,
                      agora::rtc::CONNECTION_CHANGED_REASON_TYPE reason) override {
    logger_.event("rtc_reconnecting", {{"reason", std::to_string(reason)}});
  }
  void onReconnected(const agora::rtc::TConnectionInfo &,
                     agora::rtc::CONNECTION_CHANGED_REASON_TYPE reason) override {
    logger_.event("rtc_reconnected", {{"reason", std::to_string(reason)}});
  }
  void onConnectionLost(const agora::rtc::TConnectionInfo &) override {
    logger_.event("rtc_connection_lost");
  }
  void onLastmileQuality(agora::rtc::QUALITY_TYPE) override {}
  void onLastmileProbeResult(const agora::rtc::LastmileProbeResult &) override {}
  void onTokenPrivilegeWillExpire(const char *) override {
    logger_.event("rtc_token_will_expire");
  }
  void onTokenPrivilegeDidExpire() override { logger_.event("rtc_token_expired"); }
  void onConnectionFailure(const agora::rtc::TConnectionInfo &,
                           agora::rtc::CONNECTION_CHANGED_REASON_TYPE reason) override {
    {
      std::lock_guard<std::mutex> lock(mutex_);
      failed_ = true;
    }
    logger_.event("rtc_connection_failure", {{"reason", std::to_string(reason)}});
    condition_.notify_all();
  }
  void onUserJoined(agora::user_id_t user_id) override {
    logger_.event("rtc_remote_user_joined", {{"uid", user_id == nullptr ? "" : user_id}});
  }
  void onUserLeft(agora::user_id_t user_id,
                  agora::rtc::USER_OFFLINE_REASON_TYPE reason) override {
    logger_.event("rtc_remote_user_left",
                  {{"uid", user_id == nullptr ? "" : user_id},
                   {"reason", std::to_string(reason)}});
  }
  void onTransportStats(const agora::rtc::RtcStats &) override {}
  void onChannelMediaRelayStateChanged(int state, int code) override {
    logger_.event("rtc_relay_state", {{"state", std::to_string(state)},
                                       {"code", std::to_string(code)}});
  }
  void onError(agora::ERROR_CODE_TYPE error, const char *message) override {
    logger_.event("rtc_error", {{"code", std::to_string(error)},
                                 {"message", message == nullptr ? "" : message}});
  }

 private:
  JsonlLogger &logger_;
  std::mutex mutex_;
  std::condition_variable condition_;
  bool connected_{false};
  bool failed_{false};
};

class ReceivedAudioObserver final : public agora::media::IAudioFrameObserverBase {
 public:
  ReceivedAudioObserver(const std::string &path, JsonlLogger &logger)
      : output_(path, std::ios::binary | std::ios::trunc), logger_(logger) {
    if (!output_) throw std::runtime_error("cannot open received PCM evidence file: " + path);
  }

  bool onPlaybackAudioFrame(const char *, AudioFrame &) override { return true; }
  bool onRecordAudioFrame(const char *, AudioFrame &) override { return true; }
  bool onMixedAudioFrame(const char *, AudioFrame &) override { return true; }
  bool onPlaybackAudioFrameBeforeMixing(
      const char *, agora::media::base::user_id_t user_id, AudioFrame &frame) override {
    const std::size_t size = static_cast<std::size_t>(frame.samplesPerChannel) *
                             static_cast<std::size_t>(frame.channels) *
                             static_cast<std::size_t>(frame.bytesPerSample);
    if (frame.buffer != nullptr && size != 0) {
      std::lock_guard<std::mutex> lock(mutex_);
      output_.write(static_cast<const char *>(frame.buffer), static_cast<std::streamsize>(size));
      output_.flush();
      const auto previous = bytes_.fetch_add(size);
      if (previous == 0) {
        logger_.event("convoai_audio_first_frame",
                      {{"uid", user_id == nullptr ? "" : user_id},
                       {"sample_rate", std::to_string(frame.samplesPerSec)},
                       {"channels", std::to_string(frame.channels)}});
      }
    }
    return true;
  }
  bool onEarMonitoringAudioFrame(AudioFrame &) override { return true; }
  AudioParams getEarMonitoringAudioParams() override { return AudioParams(); }
  int getObservedAudioFramePosition() override { return 0; }
  AudioParams getPlaybackAudioParams() override { return AudioParams(); }
  AudioParams getRecordAudioParams() override { return AudioParams(); }
  AudioParams getMixedAudioParams() override { return AudioParams(); }

  std::uint64_t bytes() const { return bytes_.load(); }

 private:
  std::ofstream output_;
  JsonlLogger &logger_;
  std::mutex mutex_;
  std::atomic<std::uint64_t> bytes_{0};
};

class AgoraGatewayTransport final : public MediaTransport {
 public:
  AgoraGatewayTransport(TransportConfig config, JsonlLogger &logger)
      : config_(std::move(config)), logger_(logger), connection_observer_(logger),
        audio_observer_(config_.received_pcm_path, logger) {}

  ~AgoraGatewayTransport() override { stop(); }

  const char *name() const override { return "agora_server_gateway_fallback"; }

  void start() override {
    if (service_ != nullptr) throw std::runtime_error("transport already started");

    service_ = createAgoraService();
    if (service_ == nullptr) throw std::runtime_error("createAgoraService failed");
    agora::base::AgoraServiceConfiguration service_config;
    service_config.appId = config_.app_id.c_str();
    service_config.enableAudioProcessor = true;
    service_config.enableAudioDevice = false;
    service_config.enableVideo = true;
    service_config.useStringUid = false;
    service_config.logConfig.filePath = config_.sdk_log_path.c_str();
    service_config.logConfig.fileSizeInKB = 8 * 1024;
    service_config.audioScenario = agora::rtc::AUDIO_SCENARIO_DEFAULT;
    const int initialize_result = service_->initialize(service_config);
    if (initialize_result != 0) {
      throw std::runtime_error("Agora service initialize failed: " +
                               std::to_string(initialize_result));
    }

    agora::rtc::RtcConnectionConfiguration connection_config;
    connection_config.autoSubscribeAudio = true;
    connection_config.autoSubscribeVideo = false;
    connection_config.clientRoleType = agora::rtc::CLIENT_ROLE_BROADCASTER;
    connection_config.enableAudioRecordingOrPlayout = false;
    connection_config.isInteractiveAudience = true;
    connection_ = service_->createRtcConnection(connection_config);
    if (!connection_) throw std::runtime_error("createRtcConnection failed");

    auto *local_user = connection_->getLocalUser();
    if (local_user == nullptr) throw std::runtime_error("getLocalUser failed");
    check_result(local_user->setPlaybackAudioFrameBeforeMixingParameters(1, 16000, 320),
                 "setPlaybackAudioFrameBeforeMixingParameters");
    check_result(local_user->registerAudioFrameObserver(&audio_observer_),
                 "registerAudioFrameObserver");
    audio_observer_registered_ = true;
    check_result(connection_->registerObserver(&connection_observer_), "register connection observer");
    connection_observer_registered_ = true;

    factory_ = service_->createMediaNodeFactory();
    if (!factory_) throw std::runtime_error("createMediaNodeFactory failed");
    audio_sender_ = factory_->createAudioPcmDataSender();
    video_sender_ = factory_->createVideoEncodedImageSender();
    if (!audio_sender_ || !video_sender_) throw std::runtime_error("create media sender failed");

    audio_track_ = service_->createCustomAudioTrack(audio_sender_);
    agora::rtc::SenderOptions sender_options;
    sender_options.ccMode = agora::rtc::TCcMode::CC_ENABLED;
    video_track_ = service_->createCustomVideoTrack(video_sender_, sender_options);
    if (!audio_track_ || !video_track_) throw std::runtime_error("create custom media track failed");

    agora::rtc::VideoEncoderConfiguration encoder_config;
    encoder_config.codecType = agora::rtc::VIDEO_CODEC_H264;
    check_result(video_track_->setVideoEncoderConfiguration(encoder_config),
                 "setVideoEncoderConfiguration");
    check_result(audio_track_->setEnabled(true), "enable audio track");
    check_result(video_track_->setEnabled(true), "enable video track");

    check_result(connection_->connect(config_.token.c_str(), config_.channel.c_str(),
                                      config_.uid.c_str()),
                 "connect");
    if (!connection_observer_.wait_connected(std::chrono::seconds(12))) {
      throw std::runtime_error("RTC connection did not reach connected state within 12 seconds");
    }
    check_result(local_user->publishAudio(audio_track_), "publish audio");
    check_result(local_user->publishVideo(video_track_), "publish video");
    published_ = true;
    logger_.event("rtc_tracks_published", {{"audio", "pcm_s16le_16k_mono"},
                                            {"video", "h264_annexb"}});
  }

  bool send_h264(const std::uint8_t *data, std::size_t size, bool key_frame,
                 std::int64_t timestamp_ms) override {
    agora::rtc::EncodedVideoFrameInfo info;
    info.captureTimeMs = timestamp_ms;
    info.decodeTimeMs = timestamp_ms;
    info.presentationMs = timestamp_ms;
    info.width = config_.width;
    info.height = config_.height;
    info.codecType = agora::rtc::VIDEO_CODEC_H264;
    info.frameType = key_frame ? agora::rtc::VIDEO_FRAME_TYPE_KEY_FRAME
                               : agora::rtc::VIDEO_FRAME_TYPE_DELTA_FRAME;
    info.streamType = agora::rtc::VIDEO_STREAM_HIGH;
    info.framesPerSecond = config_.fps;
    return video_sender_ && video_sender_->sendEncodedVideoImage(data, size, info);
  }

  bool send_pcm16(const std::uint8_t *data, std::size_t size,
                  std::int64_t timestamp_ms) override {
    constexpr std::size_t kBytesPerSample = 2;
    constexpr std::size_t kChannels = 1;
    const std::size_t samples = size / (kBytesPerSample * kChannels);
    return audio_sender_ &&
           audio_sender_->sendAudioPcmData(data, 0, timestamp_ms, samples,
                                           agora::rtc::TWO_BYTES_PER_SAMPLE,
                                           kChannels, 16000) == 0;
  }

  std::uint64_t received_audio_bytes() const override { return audio_observer_.bytes(); }

  bool rtm_ready() const override { return false; }

  bool publish_rtm(const std::string &) override { return false; }

  void stop() override {
    if (service_ == nullptr) return;
    auto *local_user = connection_ ? connection_->getLocalUser() : nullptr;
    if (local_user != nullptr && published_) {
      local_user->unpublishAudio(audio_track_);
      local_user->unpublishVideo(video_track_);
      published_ = false;
    }
    if (local_user != nullptr && audio_observer_registered_) {
      local_user->unregisterAudioFrameObserver(&audio_observer_);
      audio_observer_registered_ = false;
    }
    if (connection_ && connection_observer_registered_) {
      connection_->unregisterObserver(&connection_observer_);
      connection_observer_registered_ = false;
    }
    if (connection_) connection_->disconnect();
    video_track_ = nullptr;
    audio_track_ = nullptr;
    video_sender_ = nullptr;
    audio_sender_ = nullptr;
    factory_ = nullptr;
    connection_ = nullptr;
    service_->release();
    service_ = nullptr;
    logger_.event("rtc_transport_stopped",
                  {{"received_audio_bytes", std::to_string(audio_observer_.bytes())}});
  }

 private:
  static void check_result(int result, const std::string &operation) {
    if (result < 0) throw std::runtime_error(operation + " failed: " + std::to_string(result));
  }

  TransportConfig config_;
  JsonlLogger &logger_;
  ConnectionObserver connection_observer_;
  ReceivedAudioObserver audio_observer_;
  agora::base::IAgoraService *service_{nullptr};
  agora::agora_refptr<agora::rtc::IRtcConnection> connection_;
  agora::agora_refptr<agora::rtc::IMediaNodeFactory> factory_;
  agora::agora_refptr<agora::rtc::IAudioPcmDataSender> audio_sender_;
  agora::agora_refptr<agora::rtc::IVideoEncodedImageSender> video_sender_;
  agora::agora_refptr<agora::rtc::ILocalAudioTrack> audio_track_;
  agora::agora_refptr<agora::rtc::ILocalVideoTrack> video_track_;
  bool audio_observer_registered_{false};
  bool connection_observer_registered_{false};
  bool published_{false};
};

}  // namespace

std::unique_ptr<MediaTransport> create_media_transport(
    const TransportConfig &config, JsonlLogger &logger) {
  return std::make_unique<AgoraGatewayTransport>(config, logger);
}

}  // namespace simulator
