#pragma once

#include <cstdint>
#include <string>

namespace simulator {

struct Config {
  std::string app_id;
  std::string token;
  std::string channel;
  std::string uid{"4001"};
  std::string rtm_token;
  std::string rtm_uid;
  std::string rtm_channel;
  std::string video_path{"fixtures/demo.h264"};
  std::string audio_path{"fixtures/question-16k-mono.pcm"};
  std::string log_dir{"logs"};
  std::string evidence_dir{"evidence"};
  int width{352};
  int height{288};
  int fps{25};
  int duration_seconds{30};
  bool enable_video{true};
  bool enable_audio{true};
  bool enable_rtm{true};
  bool validate_only{false};
};

Config parse_config(int argc, char **argv);
std::string usage(const char *program);

}  // namespace simulator
