#include "simulator/config.h"

#include <cstdlib>
#include <stdexcept>
#include <string>

namespace simulator {
namespace {

std::string env_or(const char *name, const std::string &fallback = {}) {
  const char *value = std::getenv(name);
  return value == nullptr ? fallback : value;
}

int parse_positive(const std::string &name, const std::string &value) {
  try {
    const int parsed = std::stoi(value);
    if (parsed <= 0) {
      throw std::runtime_error("");
    }
    return parsed;
  } catch (...) {
    throw std::runtime_error(name + " must be a positive integer");
  }
}

}  // namespace

std::string usage(const char *program) {
  return std::string("Usage: ") + program + R"( [options]
  --app-id VALUE       Agora App ID (or AGORA_APP_ID)
  --token VALUE        RTC token (or AGORA_TOKEN)
  --channel VALUE      RTC channel (or AGORA_CHANNEL)
  --uid VALUE          numeric publisher UID, default 4001 (or AGORA_UID)
  --rtm-token VALUE    RTM token, defaults to RTC token (or AGORA_RTM_TOKEN)
  --rtm-uid VALUE      RTM user ID, defaults to UID (or AGORA_RTM_UID)
  --rtm-channel VALUE  RTM pub/sub channel, defaults to RTC channel
  --disable-rtm        skip RTM login, subscribe and publish probe
  --video PATH         Annex-B H.264 with AUD NAL units
  --audio PATH         signed 16-bit little-endian, 16 kHz, mono PCM
  --disable-video      do not open or publish the H.264 fixture
  --disable-audio      do not open or publish the PCM fixture
  --width N            encoded video width, default 352
  --height N           encoded video height, default 288
  --fps N              encoded video frame rate, default 25
  --duration N         run duration in seconds, default 30
  --log-dir PATH       JSONL and Agora SDK log directory
  --evidence-dir PATH  received ConvoAI PCM output directory
  --validate-only      parse fixtures without joining RTC
  --help               show this text
)";
}

Config parse_config(int argc, char **argv) {
  Config config;
  config.app_id = env_or("AGORA_APP_ID");
  config.token = env_or("AGORA_TOKEN");
  config.channel = env_or("AGORA_CHANNEL");
  config.uid = env_or("AGORA_UID", config.uid);
  config.rtm_token = env_or("AGORA_RTM_TOKEN");
  config.rtm_uid = env_or("AGORA_RTM_UID");
  config.rtm_channel = env_or("AGORA_RTM_CHANNEL");

  auto require_value = [&](int &index, const std::string &option) {
    if (++index >= argc) {
      throw std::runtime_error(option + " requires a value");
    }
    return std::string(argv[index]);
  };

  for (int i = 1; i < argc; ++i) {
    const std::string option(argv[i]);
    if (option == "--app-id") config.app_id = require_value(i, option);
    else if (option == "--token") config.token = require_value(i, option);
    else if (option == "--channel") config.channel = require_value(i, option);
    else if (option == "--uid") config.uid = require_value(i, option);
    else if (option == "--rtm-token") config.rtm_token = require_value(i, option);
    else if (option == "--rtm-uid") config.rtm_uid = require_value(i, option);
    else if (option == "--rtm-channel") config.rtm_channel = require_value(i, option);
    else if (option == "--disable-rtm") config.enable_rtm = false;
    else if (option == "--video") config.video_path = require_value(i, option);
    else if (option == "--audio") config.audio_path = require_value(i, option);
    else if (option == "--disable-video") config.enable_video = false;
    else if (option == "--disable-audio") config.enable_audio = false;
    else if (option == "--log-dir") config.log_dir = require_value(i, option);
    else if (option == "--evidence-dir") config.evidence_dir = require_value(i, option);
    else if (option == "--width") config.width = parse_positive(option, require_value(i, option));
    else if (option == "--height") config.height = parse_positive(option, require_value(i, option));
    else if (option == "--fps") config.fps = parse_positive(option, require_value(i, option));
    else if (option == "--duration") config.duration_seconds = parse_positive(option, require_value(i, option));
    else if (option == "--validate-only") config.validate_only = true;
    else if (option == "--help") throw std::runtime_error(usage(argv[0]));
    else throw std::runtime_error("unknown option: " + option + "\n" + usage(argv[0]));
  }

  if (!config.validate_only) {
    if (!config.enable_video && !config.enable_audio) {
      throw std::runtime_error("video and audio cannot both be disabled");
    }
    if (config.app_id.size() != 32) throw std::runtime_error("AGORA_APP_ID must contain 32 characters");
    if (config.channel.empty()) throw std::runtime_error("AGORA_CHANNEL is required");
    if (config.token.empty()) throw std::runtime_error("AGORA_TOKEN is required");
    if (config.rtm_token.empty()) config.rtm_token = config.token;
    if (config.rtm_uid.empty()) config.rtm_uid = config.uid;
    if (config.rtm_channel.empty()) config.rtm_channel = config.channel;
  }
  return config;
}

}  // namespace simulator
