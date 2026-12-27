#include "replay.hpp"
#include "modules/ModuleRegistry.hpp"
#include "core/WorldRenderPass.hpp"
#include "core/RenderState.hpp"
#include "config/ConfigManager.hpp"
#include "sdk/world/NearbyActors.hpp"
#include <bedrocktools/memory/Signatures.hpp>
#include <bedrocktools/sdk/Memory.hpp>
#include <bedrocktools/sdk/Offsets.hpp>
#include <bedrocktools/events/EventBus.hpp>
#include <pl/ModMenu.hpp>
#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <ctime>
#include <filesystem>
#include <fstream>

namespace fs = std::filesystem;
using bedrocktools::sdk::Vec3;

typedef void (*Tessellator_begin_t)(void*, void*, int, int, int);
typedef void (*Tessellator_color_t)(void*, float, float, float, float);
typedef void (*Tessellator_vertex_t)(void*, float, float, float);
typedef void (*MeshHelpers_renderMeshImmediately_t)(void*, void*, void*, char*);
typedef bool (*Actor_isPlayer_t)(void*);

static ReplayModule* g_replay = nullptr;
static Tessellator_begin_t s_tessBegin = nullptr;
static Tessellator_color_t s_tessColor = nullptr;
static Tessellator_vertex_t s_tessVertex = nullptr;
static MeshHelpers_renderMeshImmediately_t s_renderMesh = nullptr;
static Actor_isPlayer_t s_isPlayer = nullptr;

static constexpr int kMobActorType = 0x100;
static constexpr size_t kMaxFrames = 20 * 60 * 5;  // 5 minutes @ 20 tps
static constexpr size_t kMaxOthers = 48;
static constexpr uint32_t kMagic = 0x31525442;     // "BTR1"

// ---------- reading actor data (same offsets hitbox.cpp uses) ----------

static bool readSnap(void* actor, ReplayModule::Snap& out) {
    using namespace bedrocktools::sdk::offsets;
    if (!actor) return false;
    uintptr_t a = (uintptr_t)actor;
    uintptr_t built = *(uintptr_t*)(a + Actor::mStateVectorComponent);
    if (!built) return false;
    uintptr_t aabbComp = *(uintptr_t*)(a + Actor::mStateVectorComponent + BuiltInActorComponents::mAABBShapeComponent);
    if (!aabbComp) return false;
    const float* v = (const float*)(aabbComp + AABBShapeComponent::mAABB);
    for (int i = 0; i < 6; ++i) if (!std::isfinite(v[i])) return false;
    if (v[3] <= v[0] || v[4] <= v[1] || v[5] <= v[2]) return false;
    out.minX = v[0]; out.minY = v[1]; out.minZ = v[2];
    out.maxX = v[3]; out.maxY = v[4]; out.maxZ = v[5];
    out.pitch = 0.f; out.yaw = 0.f;
    uintptr_t rot = *(uintptr_t*)(a + Actor::mActorRotationComponent);
    if (rot) {
        out.pitch = ((const float*)rot)[0];
        out.yaw = ((const float*)rot)[1];
    }
    return true;
}

static bool hasMobCategory(void* actor) {
    uint32_t cats = *(uint32_t*)((uintptr_t)actor + bedrocktools::sdk::offsets::Actor::mCategories);
    return (cats & 2) != 0;
}

// ---------- module ----------

ReplayModule::ReplayModule()
    : Module("Replay", "Record your session and play it back as ghost hitboxes.") {
    showInMenu = true;
    g_replay = this;
}

ReplayModule::~ReplayModule() {
    if (g_replay == this) g_replay = nullptr;
}

static void renderCb(void* lr, void* sc) {
    if (g_replay && g_replay->enabled) g_replay->render(lr, sc);
}

void ReplayModule::onInit() {
    using bedrocktools::memory::resolve;
    using bedrocktools::memory::SignatureId;
    if (auto p = resolve(SignatureId::TessellatorBegin)) s_tessBegin = (Tessellator_begin_t)p;
    if (auto p = resolve(SignatureId::TessellatorColor)) s_tessColor = (Tessellator_color_t)p;
    if (auto p = resolve(SignatureId::TessellatorVertex)) s_tessVertex = (Tessellator_vertex_t)p;
    if (auto p = resolve(SignatureId::MeshHelpersRenderMeshImmediately2)) s_renderMesh = (MeshHelpers_renderMeshImmediately_t)p;
    if (auto p = resolve(SignatureId::ActorIsPlayer)) s_isPlayer = (Actor_isPlayer_t)p;

    bedrocktools::sdk::NearbyActors::initialize();

    bedrocktools::events::bus().subscribe<bedrocktools::events::LocalPlayerTickEvent>([](auto& e) {
        if (g_replay && g_replay->enabled) g_replay->onTick(e.player);
    });
}

void ReplayModule::onEnable() {
    bedrocktools::core::worldrender::subscribe(bedrocktools::core::worldrender::Phase::After, renderCb);
    registerButtons();
}

void ReplayModule::onDisable() {
    if (m_recording) stopRecording();
    m_playing = false;
    unregisterButtons();
}

// ---------- buttons ----------

static const char* kRecSvg = R"svg(<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 64 64"><circle cx="32" cy="32" r="18" fill="#FF3B3B"/></svg>)svg";
static const char* kRecOffSvg = R"svg(<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 64 64"><circle cx="32" cy="32" r="18" fill="none" stroke="#FF3B3B" stroke-width="6"/></svg>)svg";
static const char* kPlaySvg = R"svg(<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 64 64"><path d="M20 12 L52 32 L20 52 Z" fill="#55FF55"/></svg>)svg";
static const char* kPlayOffSvg = R"svg(<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 64 64"><path d="M20 12 L52 32 L20 52 Z" fill="none" stroke="#55FF55" stroke-width="6"/></svg>)svg";
static const char* kRestartSvg = R"svg(<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 64 64"><path d="M14 14 V50 M20 32 L50 14 V50 Z" fill="#FFFFFF" stroke="#FFFFFF" stroke-width="5"/></svg>)svg";

void ReplayModule::registerButtons() {
    using namespace pl::modmenu;
    ButtonBuilder("bedrocktools.Replay.Record", "Record")
        .moduleId(moduleId)
        .behavior(ButtonBehavior::Toggle)
        .stylePreset(ButtonStylePreset::Accent)
        .styleColors(0x00000001, 0x00000001, 0x00000001)
        .svgIcon(kRecOffSvg)
        .activeSvgIcon(kRecSvg)
        .onEvent([this](std::string_view, ButtonEvent ev, float value) {
            if (ev != ButtonEvent::StateChanged) return;
            if (value > 0.5f) startRecording(); else stopRecording();
        })
        .registerButton();

    ButtonBuilder("bedrocktools.Replay.Play", "Play")
        .moduleId(moduleId)
        .behavior(ButtonBehavior::Toggle)
        .stylePreset(ButtonStylePreset::Accent)
        .styleColors(0x00000001, 0x00000001, 0x00000001)
        .svgIcon(kPlayOffSvg)
        .activeSvgIcon(kPlaySvg)
        .onEvent([this](std::string_view, ButtonEvent ev, float value) {
            if (ev != ButtonEvent::StateChanged) return;
            if (value > 0.5f) startPlaying(); else stopPlaying();
        })
        .registerButton();

    ButtonBuilder("bedrocktools.Replay.Restart", "Restart")
        .moduleId(moduleId)
        .behavior(ButtonBehavior::Toggle)
        .stylePreset(ButtonStylePreset::Accent)
        .styleColors(0x00000001, 0x00000001, 0x00000001)
        .svgIcon(kRestartSvg)
        .activeSvgIcon(kRestartSvg)
        .onEvent([this](std::string_view, ButtonEvent ev, float) {
            if (ev == ButtonEvent::StateChanged) restart();
        })
        .registerButton();
}

void ReplayModule::unregisterButtons() {
    pl::modmenu::unregisterButton("bedrocktools.Replay.Record");
    pl::modmenu::unregisterButton("bedrocktools.Replay.Play");
    pl::modmenu::unregisterButton("bedrocktools.Replay.Restart");
}

// ---------- state ----------

void ReplayModule::startRecording() {
    if (m_recording) return;
    m_playing = false;
    {
        std::lock_guard<std::mutex> lk(m_mutex);
        m_frames.clear();
        m_frames.reserve(1200);
    }
    m_recording = true;
    m_status = "Recording";
}

void ReplayModule::stopRecording() {
    if (!m_recording) return;
    m_recording = false;
    std::string path;
    {
        char name[64];
        std::time_t t = std::time(nullptr);
        std::tm tm{};
        localtime_r(&t, &tm);
        std::strftime(name, sizeof(name), "replay_%Y%m%d_%H%M%S.btr", &tm);
        path = replayDir() + "/" + name;
    }
    m_status = saveToFile(path) ? "Saved " + fs::path(path).filename().string() : "Save failed";
}

void ReplayModule::startPlaying() {
    if (m_recording) { m_status = "Stop recording first"; return; }
    {
        std::lock_guard<std::mutex> lk(m_mutex);
        if (m_frames.empty()) {
            std::string newest = newestReplay();
            if (newest.empty() || !loadFromFile(newest)) {
                m_status = "No replay found";
                return;
            }
        }
    }
    m_playTick = 0.0;
    m_lastNs = 0;
    m_playing = true;
    m_status = "Playing";
}

void ReplayModule::stopPlaying() {
    m_playing = false;
    if (!m_recording) m_status = "Idle";
}

void ReplayModule::restart() {
    m_playTick = 0.0;
    m_lastNs = 0;
}

// ---------- tick (recording) ----------

void ReplayModule::onTick(void* player) {
    if (!m_recording || !player) return;
    Frame f;
    if (!readSnap(player, f.self)) return;
    f.self.kind = 0;

    const bedrocktools::sdk::NearbyActors nearby{
        static_cast<bedrocktools::sdk::Actor*>(player), {m_range, m_range, m_range}, kMobActorType};
    for (const auto& entry : nearby.entries()) {
        if (f.others.size() >= kMaxOthers) break;
        void* actor = entry.actor;
        if (!actor || actor == player) continue;
        const bool isPlayer = s_isPlayer && s_isPlayer(actor);
        if (!isPlayer && !hasMobCategory(actor)) continue;
        Snap s;
        if (!readSnap(actor, s)) continue;
        s.kind = isPlayer ? 1 : 2;
        f.others.push_back(s);
    }

    std::lock_guard<std::mutex> lk(m_mutex);
    if (m_frames.size() >= kMaxFrames) {
        // auto-stop at the cap (saved on the next UI thread call path)
        m_recording = false;
        m_status = "Max length reached";
        return;
    }
    m_frames.push_back(std::move(f));
}

// ---------- file io ----------

std::string ReplayModule::replayDir() const {
    fs::path base = fs::path(bedrocktools::config::ConfigManager::get().getConfigPath()).parent_path();
    fs::path dir = base / "replays";
    std::error_code ec;
    fs::create_directories(dir, ec);
    return dir.string();
}

std::string ReplayModule::newestReplay() const {
    std::string best;
    std::error_code ec;
    for (auto& e : fs::directory_iterator(replayDir(), ec)) {
        if (e.path().extension() != ".btr") continue;
        std::string p = e.path().string();
        if (p > best) best = p;  // names are timestamped, so lexical order == time order
    }
    return best;
}

bool ReplayModule::saveToFile(const std::string& path) {
    std::lock_guard<std::mutex> lk(m_mutex);
    if (m_frames.empty()) return false;
    std::ofstream out(path, std::ios::binary);
    if (!out) return false;
    uint32_t magic = kMagic, count = (uint32_t)m_frames.size();
    out.write((const char*)&magic, 4);
    out.write((const char*)&count, 4);
    for (const auto& f : m_frames) {
        out.write((const char*)&f.self, sizeof(Snap));
        uint16_t n = (uint16_t)f.others.size();
        out.write((const char*)&n, 2);
        if (n) out.write((const char*)f.others.data(), n * sizeof(Snap));
    }
    return (bool)out;
}

// caller holds m_mutex (startPlaying) - do not lock here
bool ReplayModule::loadFromFile(const std::string& path) {
    std::ifstream in(path, std::ios::binary);
    if (!in) return false;
    uint32_t magic = 0, count = 0;
    in.read((char*)&magic, 4);
    in.read((char*)&count, 4);
    if (!in || magic != kMagic || count == 0 || count > kMaxFrames) return false;
    std::vector<Frame> frames;
    frames.reserve(count);
    for (uint32_t i = 0; i < count; ++i) {
        Frame f;
        uint16_t n = 0;
        in.read((char*)&f.self, sizeof(Snap));
        in.read((char*)&n, 2);
        if (!in || n > kMaxOthers) return false;
        f.others.resize(n);
        if (n) in.read((char*)f.others.data(), n * sizeof(Snap));
        if (!in) return false;
        frames.push_back(std::move(f));
    }
    m_frames = std::move(frames);
    return true;
}

// ---------- HUD ----------

void ReplayModule::onFrame() {
    if (!enabled) return;

    // advance playback clock
    if (m_playing) {
        int64_t now = std::chrono::duration_cast<std::chrono::nanoseconds>(
            std::chrono::steady_clock::now().time_since_epoch()).count();
        if (m_lastNs != 0) {
            double dt = (now - m_lastNs) / 1e9;
            m_playTick += dt * 20.0 * m_timeScale;
        }
        m_lastNs = now;
        size_t total;
        { std::lock_guard<std::mutex> lk(m_mutex); total = m_frames.size(); }
        if (total && m_playTick >= (double)total - 1.0) {
            if (m_loop) m_playTick = 0.0;
            else { m_playTick = (double)total - 1.0; m_playing = false; m_status = "Finished"; }
        }
    }

    size_t total;
    { std::lock_guard<std::mutex> lk(m_mutex); total = m_frames.size(); }

    char buf[96];
    if (m_recording) {
        std::snprintf(buf, sizeof(buf), "REC %d:%02d", (int)(total / 1200), (int)((total / 20) % 60));
    } else if (m_playing) {
        std::snprintf(buf, sizeof(buf), "PLAY %d/%d (x%.1f)", (int)m_playTick / 20, (int)(total / 20), m_timeScale);
    } else {
        std::snprintf(buf, sizeof(buf), "Replay: %s", m_status.c_str());
    }
    std::string text = buf;

    float width = (float)text.size() * m_size * 0.55f + 12.0f;
    std::vector<PLModMenu_DrawCommand> cmds;

    PLModMenu_DrawCommand bg = {};
    bg.type = PL_DRAW_RECT_FILLED;
    bg.x = hudPosX; bg.y = hudPosY; bg.w = width; bg.h = m_size + 8.0f;
    bg.color = 0x80000000;
    cmds.push_back(bg);

    PLModMenu_DrawCommand t = {};
    t.type = PL_DRAW_TEXT;
    t.x = hudPosX; t.y = hudPosY; t.w = width; t.h = m_size + 8.0f;
    t.color = m_recording ? 0xFFFF5555 : (m_playing ? 0xFF55FF55 : 0xFFFFFFFF);
    t.size = m_size;
    t.text = text.c_str();
    cmds.push_back(t);

    submitDrawCommands(moduleId, cmds);
}

// ---------- world overlay (playback) ----------

void ReplayModule::render(void* levelRenderer, void* screenContext) {
    if (!m_playing) return;
    if (!s_tessBegin || !s_tessColor || !s_tessVertex || !s_renderMesh) return;
    if (!screenContext || (uintptr_t)screenContext < 0x1000) return;

    uintptr_t tessPtr = *(uintptr_t*)((uintptr_t)screenContext + bedrocktools::sdk::offsets::ScreenContext::mTessellator);
    if (!tessPtr || tessPtr < 0x1000) return;
    void* tess = (void*)tessPtr;

    uintptr_t lrp = *(uintptr_t*)((uintptr_t)levelRenderer + bedrocktools::sdk::offsets::LevelRenderer::mLevelRendererPlayer);
    if (!lrp || lrp < 0x1000) return;

    const float camX = *(float*)(lrp + bedrocktools::sdk::offsets::LevelRendererPlayer::mCamPos);
    const float camY = *(float*)(lrp + bedrocktools::sdk::offsets::LevelRendererPlayer::mCamPos + 4);
    const float camZ = *(float*)(lrp + bedrocktools::sdk::offsets::LevelRendererPlayer::mCamPos + 8);

    auto* mat = bedrocktools::core::selectionBoxMaterial(reinterpret_cast<void*>(lrp));
    if (!mat) return;
    bedrocktools::core::ScopedShaderColor shaderColor(screenContext);
    if (!shaderColor) return;

    struct Line { Vec3 a, b; uint32_t color; };
    std::array<Line, 512> lines;
    size_t count = 0;

    const auto flush = [&] {
        if (!count) return;
        s_tessBegin(tess, nullptr, 4, (int)(count * 2), 0);
        uint32_t prev = 0;
        for (size_t i = 0; i < count; ++i) {
            const auto& l = lines[i];
            if (i == 0 || l.color != prev) {
                s_tessColor(tess, ((l.color >> 16) & 0xFF) / 255.f, ((l.color >> 8) & 0xFF) / 255.f,
                            (l.color & 0xFF) / 255.f, ((l.color >> 24) & 0xFF) / 255.f);
                prev = l.color;
            }
            s_tessVertex(tess, l.a.x - camX, l.a.y - camY, l.a.z - camZ);
            s_tessVertex(tess, l.b.x - camX, l.b.y - camY, l.b.z - camZ);
        }
        alignas(8) char meshData[bedrocktools::sdk::offsets::OverlayMesh::RenderMeshDataSize]{};
        s_renderMesh(screenContext, tess, mat, meshData);
        count = 0;
    };
    const auto line = [&](Vec3 a, Vec3 b, uint32_t c) {
        if (count == lines.size()) flush();
        lines[count++] = {a, b, c};
    };
    const auto box = [&](const Snap& s, uint32_t c) {
        const Vec3 mn{s.minX, s.minY, s.minZ}, mx{s.maxX, s.maxY, s.maxZ};
        const Vec3 p[8] = {
            {mn.x, mn.y, mn.z}, {mx.x, mn.y, mn.z}, {mx.x, mn.y, mx.z}, {mn.x, mn.y, mx.z},
            {mn.x, mx.y, mn.z}, {mx.x, mx.y, mn.z}, {mx.x, mx.y, mx.z}, {mn.x, mx.y, mx.z}};
        for (int i = 0; i < 4; ++i) {
            line(p[i], p[(i + 1) % 4], c);
            line(p[4 + i], p[4 + (i + 1) % 4], c);
            line(p[i], p[4 + i], c);
        }
        // look direction line from eye height
        constexpr float rad = 3.14159265f / 180.f;
        const float eyeY = mn.y + (mx.y - mn.y) * 0.85f;
        const Vec3 st{(mn.x + mx.x) * 0.5f, eyeY, (mn.z + mx.z) * 0.5f};
        const float yaw = s.yaw * rad, pitch = s.pitch * rad, h = std::cos(pitch);
        line(st, {st.x - std::sin(yaw) * h * 1.5f, st.y - std::sin(pitch) * 1.5f, st.z + std::cos(yaw) * h * 1.5f}, 0xFFFFFFFF);
    };

    {
        std::lock_guard<std::mutex> lk(m_mutex);
        if (m_frames.empty()) return;
        const size_t idx = std::min((size_t)m_playTick, m_frames.size() - 1);
        const Frame& cur = m_frames[idx];

        // path trail of the recorded player (feet position)
        if (m_showTrail) {
            const size_t from = idx > 400 ? idx - 400 : 0;
            for (size_t i = from + 1; i <= idx; ++i) {
                const Snap& a = m_frames[i - 1].self;
                const Snap& b = m_frames[i].self;
                line({(a.minX + a.maxX) * .5f, a.minY + 0.05f, (a.minZ + a.maxZ) * .5f},
                     {(b.minX + b.maxX) * .5f, b.minY + 0.05f, (b.minZ + b.maxZ) * .5f}, 0xFFFFFF00);
            }
        }

        box(cur.self, 0xFF55FF55);
        if (m_showOthers) {
            for (const auto& o : cur.others) box(o, o.kind == 1 ? 0xFF00FFFF : 0xFFFFA500);
        }
    }

    flush();
}

// ---------- config ----------

void ReplayModule::loadConfig(const nlohmann::json& j) {
    Module::loadConfig(j);
    hudPosX = j.value("hudPosX", hudPosX);
    hudPosY = j.value("hudPosY", hudPosY);
    isHudModule = j.value("isHudModule", isHudModule);
    m_size = j.value("m_size", m_size);
    m_timeScale = j.value("m_timeScale", m_timeScale);
    m_loop = j.value("m_loop", m_loop);
    m_showTrail = j.value("m_showTrail", m_showTrail);
    m_showOthers = j.value("m_showOthers", m_showOthers);
    m_range = j.value("m_range", m_range);
}

void ReplayModule::saveConfig(nlohmann::json& j) {
    Module::saveConfig(j);
    j["hudPosX"] = hudPosX;
    j["hudPosY"] = hudPosY;
    j["isHudModule"] = isHudModule;
    j["m_size"] = m_size;
    j["m_timeScale"] = m_timeScale;
    j["m_loop"] = m_loop;
    j["m_showTrail"] = m_showTrail;
    j["m_showOthers"] = m_showOthers;
    j["m_range"] = m_range;
}
