#pragma once

#include "../Module.hpp"
#include <bedrocktools/sdk/Types.hpp>
#include <cstdint>
#include <mutex>
#include <string>
#include <vector>

// Replay Lite: records the local player + nearby entities every tick and plays
// the recording back as ghost hitboxes overlaid on the live world.
// (No packet/world replay - see README.)
class ReplayModule : public Module {
public:
    ReplayModule();
    ~ReplayModule() override;

    void onInit() override;
    void onEnable() override;
    void onDisable() override;
    void onFrame() override;
    void loadConfig(const nlohmann::json& j) override;
    void saveConfig(nlohmann::json& j) override;

    #pragma pack(push, 1)
    struct Snap {
        float minX, minY, minZ;
        float maxX, maxY, maxZ;
        float yaw, pitch;   // degrees, as stored by the game
        uint8_t kind;       // 0 = self, 1 = player, 2 = mob
    };
    #pragma pack(pop)

    struct Frame {
        Snap self{};
        std::vector<Snap> others;
    };

    // called from the game tick
    void onTick(void* player);
    // called from the world render pass
    void render(void* levelRenderer, void* screenContext);

    bool recording() const { return m_recording; }
    bool playing() const { return m_playing; }

private:
    void startRecording();
    void stopRecording();
    void startPlaying();
    void stopPlaying();
    void restart();
    bool saveToFile(const std::string& path);
    bool loadFromFile(const std::string& path);
    std::string replayDir() const;
    std::string newestReplay() const;
    void registerButtons();
    void unregisterButtons();

    std::mutex m_mutex;
    std::vector<Frame> m_frames;

    bool m_recording = false;
    bool m_playing = false;
    double m_playTick = 0.0;
    int64_t m_lastNs = 0;
    int m_tickCounter = 0;
    std::string m_status = "Idle";

    // config
    float hudPosX = 20.0f;
    float hudPosY = 100.0f;
    bool isHudModule = true;
    float m_size = 28.0f;
    float m_timeScale = 1.0f;
    bool m_loop = true;
    bool m_showTrail = true;
    bool m_showOthers = true;
    float m_range = 30.0f;
};
