#include <atomic>
#include <chrono>
#include <csignal>
#include <cstdint>
#include <filesystem>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <string>
#include <thread>

#include "simulator/config.h"
#include "simulator/file_media_source.h"
#include "simulator/jsonl_logger.h"
#include "simulator/transport.h"

namespace {

std::atomic<bool> running{true};

void handle_signal(int) { running = false; }

}  // namespace

int main(int argc, char **argv) {
  try {
    const auto config = simulator::parse_config(argc, argv);
    std::unique_ptr<simulator::H264FileSource> video;
    std::unique_ptr<simulator::PcmFileSource> audio;
    if (config.enable_video || config.validate_only) {
      video = std::make_unique<simulator::H264FileSource>(config.video_path);
    }
    if (config.enable_audio || config.validate_only) {
      audio = std::make_unique<simulator::PcmFileSource>(config.audio_path);
    }

    if (config.validate_only) {
      std::cout << "fixture validation passed\n"
                << "video_access_units=" << video->access_unit_count() << '\n'
                << "video_key_frames=" << video->key_frame_count() << '\n'
                << "video_bytes=" << video->byte_count() << '\n'
                << "audio_bytes=" << audio->byte_count() << '\n';
      return 0;
    }

    std::filesystem::create_directories(config.log_dir);
    std::filesystem::create_directories(config.evidence_dir);
    simulator::JsonlLogger logger(config.log_dir + "/events.jsonl");
    logger.event("simulator_start",
                 {{"channel", config.channel}, {"uid", config.uid},
                  {"video_enabled", config.enable_video ? "true" : "false"},
                  {"audio_enabled", config.enable_audio ? "true" : "false"},
                  {"video_access_units", video == nullptr ? "0" : std::to_string(video->access_unit_count())},
                  {"audio_bytes", audio == nullptr ? "0" : std::to_string(audio->byte_count())}});

    simulator::TransportConfig transport_config;
    transport_config.app_id = config.app_id;
    transport_config.token = config.token;
    transport_config.channel = config.channel;
    transport_config.uid = config.uid;
    transport_config.rtm_token = config.rtm_token;
    transport_config.rtm_uid = config.rtm_uid;
    transport_config.rtm_channel = config.rtm_channel;
    transport_config.sdk_log_path = config.log_dir + "/rtsa_sdk";
    transport_config.received_pcm_path = config.evidence_dir + "/convoai_reply_16k_mono.pcm";
    transport_config.width = config.width;
    transport_config.height = config.height;
    transport_config.fps = config.fps;
    transport_config.enable_rtm = config.enable_rtm;

    auto transport = simulator::create_media_transport(transport_config, logger);
    logger.event("transport_selected", {{"backend", transport->name()}});
    transport->start();
    bool rtm_probe_ok = true;
    if (config.enable_rtm) {
      if (transport->rtm_ready()) {
        const std::string probe =
            "{\"type\":\"ces_vlog_transport_probe\",\"channel\":\"" +
            config.channel + "\",\"uid\":\"" + config.uid + "\"}";
        rtm_probe_ok = transport->publish_rtm(probe);
        logger.event("rtm_probe", {{"result", rtm_probe_ok ? "success" : "failure"}});
      } else {
        logger.event("rtm_unavailable", {{"backend", transport->name()}});
      }
    }
    std::signal(SIGINT, handle_signal);
    std::signal(SIGTERM, handle_signal);

    using clock = std::chrono::steady_clock;
    const auto start = clock::now();
    auto next_video = start;
    auto next_audio = start;
    auto next_metrics = start + std::chrono::seconds(1);
    const auto end = start + std::chrono::seconds(config.duration_seconds);
    const auto video_interval = std::chrono::nanoseconds(1'000'000'000LL / config.fps);
    const auto audio_interval = std::chrono::milliseconds(20);
    std::uint64_t video_frames = 0;
    std::uint64_t audio_frames = 0;
    std::uint64_t send_failures = 0;

    while (running && clock::now() < end) {
      const auto now = clock::now();
      if (config.enable_audio && now >= next_audio) {
        const auto frame = audio->next_frame(640);
        const auto pts = std::chrono::duration_cast<std::chrono::milliseconds>(next_audio - start).count();
        if (!transport->send_pcm16(frame.data(), frame.size(), pts)) ++send_failures;
        ++audio_frames;
        next_audio += audio_interval;
      }
      if (config.enable_video && now >= next_video) {
        const auto &frame = video->next();
        const auto pts = std::chrono::duration_cast<std::chrono::milliseconds>(next_video - start).count();
        if (!transport->send_h264(frame.bytes.data(), frame.bytes.size(), frame.key_frame, pts)) {
          ++send_failures;
        }
        ++video_frames;
        next_video += video_interval;
      }
      if (now >= next_metrics) {
        logger.event("stream_metrics",
                     {{"video_frames", std::to_string(video_frames)},
                      {"audio_frames", std::to_string(audio_frames)},
                      {"send_failures", std::to_string(send_failures)},
                      {"received_audio_bytes", std::to_string(transport->received_audio_bytes())},
                      {"audio_file_loops", audio == nullptr ? "0" : std::to_string(audio->loop_count())}});
        next_metrics += std::chrono::seconds(1);
      }
      auto next_wakeup = end;
      if (config.enable_audio) next_wakeup = std::min(next_wakeup, next_audio);
      if (config.enable_video) next_wakeup = std::min(next_wakeup, next_video);
      std::this_thread::sleep_until(next_wakeup);
    }

    transport->stop();
    logger.event("simulator_complete",
                 {{"video_frames", std::to_string(video_frames)},
                  {"audio_frames", std::to_string(audio_frames)},
                  {"send_failures", std::to_string(send_failures)},
                  {"received_audio_bytes", std::to_string(transport->received_audio_bytes())}});
    return send_failures == 0 && rtm_probe_ok ? 0 : 2;
  } catch (const std::exception &error) {
    std::cerr << "error: " << error.what() << std::endl;
    return 1;
  }
}
