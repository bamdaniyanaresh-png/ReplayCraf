#pragma once

#include <cstdint>
#include <string_view>

namespace bedrocktools {

inline constexpr std::string_view Name = "ReplayTools";
inline constexpr std::string_view Author = "YourName";
inline constexpr std::string_view Description = "Replay recorder and ghost playback for Minecraft Bedrock on LeviLauncher (built on the BedrockTools SDK).";
inline constexpr std::string_view Version = "0.1.0";
inline constexpr std::uint32_t SdkVersion = 1;
inline constexpr std::string_view RuntimeLibrary = "libReplayTools.so";

}
