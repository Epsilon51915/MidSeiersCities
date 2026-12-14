#include "net_socket.hpp"
#include "protocol.hpp"

#include <raylib.h>

#include <algorithm>
#include <cmath>
#include <csignal>
#include <cstdint>
#include <iostream>
#include <map>
#include <poll.h>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

using namespace civnet;

namespace {

constexpr const char* BGM_FILE = "766664__larakaa__background-music-variant-01.mp3";
constexpr const char* CLICK_SFX_FILE = "amaze98-clicking-interface-select-201946.mp3";
constexpr const char* MARCH_SFX_FILE = "kave_msri-marching-site-sfx-377667.mp3";

std::string resolveAudioPath(const std::string& filename) {
    const std::string candidates[] = {
        "assets/audio/" + filename,
        "assets/" + filename,
        filename,
        "../assets/audio/" + filename,
        "../assets/" + filename,
        "../" + filename
    };
    for (const auto& path : candidates) {
        if (FileExists(path.c_str())) {
            return path;
        }
    }
    return {};
}

struct AudioManager {
    bool deviceReady = false;
    bool bgmLoaded = false;
    bool clickLoaded = false;
    bool marchLoaded = false;
    Music bgm{};
    Sound clickSfx{};
    Sound marchSfx{};

    void init() {
        InitAudioDevice();
        deviceReady = IsAudioDeviceReady();
        if (!deviceReady) {
            std::cerr << "[Audio] Audio device unavailable; running muted.\n";
            return;
        }

        if (std::string path = resolveAudioPath(BGM_FILE); !path.empty()) {
            bgm = LoadMusicStream(path.c_str());
            if (IsMusicValid(bgm)) {
                bgm.looping = true;
                SetMusicVolume(bgm, 0.5f);
                PlayMusicStream(bgm);
                bgmLoaded = true;
            }
        }
        if (std::string path = resolveAudioPath(CLICK_SFX_FILE); !path.empty()) {
            clickSfx = LoadSound(path.c_str());
            clickLoaded = IsSoundValid(clickSfx);
        }
        if (std::string path = resolveAudioPath(MARCH_SFX_FILE); !path.empty()) {
            marchSfx = LoadSound(path.c_str());
            marchLoaded = IsSoundValid(marchSfx);
        }
    }

    void update() {
        if (bgmLoaded) UpdateMusicStream(bgm);
    }

    void playClick() {
        if (!clickLoaded) return;
        if (IsSoundPlaying(clickSfx)) StopSound(clickSfx);
        PlaySound(clickSfx);
    }

    void playMarch() {
        if (!marchLoaded) return;
        if (IsSoundPlaying(marchSfx)) StopSound(marchSfx);
        PlaySound(marchSfx);
    }

    void shutdown() {
        if (bgmLoaded) {
            StopMusicStream(bgm);
            UnloadMusicStream(bgm);
            bgmLoaded = false;
        }
        if (clickLoaded) {
            UnloadSound(clickSfx);
            clickLoaded = false;
        }
        if (marchLoaded) {
            UnloadSound(marchSfx);
            marchLoaded = false;
        }
        if (deviceReady) {
            CloseAudioDevice();
            deviceReady = false;
        }
    }
};

enum class ScreenState {
    Intro,
    Lobby,
    Playing,
    GameOver
};

struct GuiUnit {
    uint32_t id = 0;
    uint32_t ownerId = 0;
    UnitType type = UnitType::Warrior;
    int32_t x = 0;
    int32_t y = 0;
    int32_t hp = 100;
    int32_t movesLeft = 0;
    int32_t buildsLeft = 0;
};

struct GuiCity {
    uint32_t id = 0;
    uint32_t ownerId = 0;
    std::string name;
    int32_t x = 0;
    int32_t y = 0;
    int32_t pop = 1;
    ProductionType producing = ProductionType::Warrior;
    int32_t productionStored = 0;
    int32_t hp = CITY_MAX_HP;
};

struct GuiPlayer {
    uint32_t id = 0;
    std::string name;
    bool isBot = false;
    bool alive = true;
    bool endedTurn = false;
    int32_t score = 0;
    int32_t gold = 0;
    int32_t wood = 0;
    int32_t iron = 0;
    int32_t science = 0;
    int32_t culture = 0;
    int32_t buildersBuilt = 0;
    uint32_t techMask = 0;
    TechId activeTech = TechId::None;
    int32_t activeTechProgress = 0;
    int32_t sciencePerTurn = 0;
};

struct GuiView {
    uint32_t myId = 0;
    uint32_t myToken = 0;
    int32_t turn = 0;
    uint32_t activePlayerId = 0;
    uint8_t turnMode = 0;
    bool gameOver = false;
    uint32_t winnerId = 0;
    std::string gameOverReason;
    int32_t width = 16;
    int32_t height = 12;
    std::vector<VisibilityState> fog;
    std::vector<TerrainType> terrain;
    std::vector<ResourceType> resources;
    std::vector<bool> developed;
    std::vector<uint32_t> tileOwners;
    std::vector<BuildingType> buildings;
    std::vector<GuiPlayer> players;
    std::vector<GuiUnit> units;
    std::vector<GuiCity> cities;
};

struct ActiveAttackAnim {
    uint32_t attackerId = 0;
    uint32_t attackerOwnerId = 0;
    UnitType attackerType = UnitType::Warrior;
    Vector2 fromWorld{};
    Vector2 toWorld{};
    bool isRanged = false;
    bool spawnedExplosion = false;
    float elapsed = 0.0f;
    float duration = 0.42f;
};

struct ActiveExplosion {
    Vector2 pos{};
    float elapsed = 0.0f;
    float duration = 0.36f;
};

void parseSnapshot(PacketReader& r, GuiView& view) {
    view.turn = r.readI32();
    view.activePlayerId = r.readU32();
    view.turnMode = r.readU8();
    view.gameOver = r.readBool();
    view.winnerId = r.readU32();
    std::string reason = r.readString();
    if (!reason.empty()) view.gameOverReason = reason;
    view.width = r.readI32();
    view.height = r.readI32();

    size_t nTiles = static_cast<size_t>(view.width * view.height);
    view.fog.resize(nTiles);
    view.terrain.resize(nTiles);
    view.resources.resize(nTiles);
    view.developed.resize(nTiles);
    view.tileOwners.resize(nTiles);
    view.buildings.resize(nTiles);
    for (size_t i = 0; i < nTiles; ++i) {
        view.fog[i] = static_cast<VisibilityState>(r.readU8());
        view.terrain[i] = static_cast<TerrainType>(r.readU8());
        view.resources[i] = static_cast<ResourceType>(r.readU8());
        view.developed[i] = r.readBool();
        view.tileOwners[i] = r.readU32();
        view.buildings[i] = static_cast<BuildingType>(r.readU8());
    }

    uint16_t np = r.readU16();
    view.players.resize(np);
    for (uint16_t i = 0; i < np; ++i) {
        view.players[i].id = r.readU32();
        view.players[i].name = r.readString();
        view.players[i].isBot = r.readBool();
        view.players[i].alive = r.readBool();
        view.players[i].endedTurn = r.readBool();
        view.players[i].score = r.readI32();
        view.players[i].gold = r.readI32();
        view.players[i].wood = r.readI32();
        view.players[i].iron = r.readI32();
        view.players[i].science = r.readI32();
        view.players[i].culture = r.readI32();
        view.players[i].buildersBuilt = r.readI32();
        view.players[i].techMask = r.readU32();
        view.players[i].activeTech = static_cast<TechId>(r.readU8());
        view.players[i].activeTechProgress = r.readI32();
        view.players[i].sciencePerTurn = r.readI32();
    }

    uint16_t nu = r.readU16();
    view.units.resize(nu);
    for (uint16_t i = 0; i < nu; ++i) {
        view.units[i].id = r.readU32();
        view.units[i].ownerId = r.readU32();
        view.units[i].type = static_cast<UnitType>(r.readU8());
        view.units[i].x = r.readI32();
        view.units[i].y = r.readI32();
        view.units[i].hp = r.readI32();
        view.units[i].movesLeft = r.readI32();
        view.units[i].buildsLeft = r.readI32();
    }

    uint16_t nc = r.readU16();
    view.cities.resize(nc);
    for (uint16_t i = 0; i < nc; ++i) {
        view.cities[i].id = r.readU32();
        view.cities[i].ownerId = r.readU32();
        view.cities[i].name = r.readString();
        view.cities[i].x = r.readI32();
        view.cities[i].y = r.readI32();
        view.cities[i].pop = r.readI32();
        view.cities[i].producing = static_cast<ProductionType>(r.readU8());
        view.cities[i].productionStored = r.readI32();
        view.cities[i].hp = r.readI32();
    }
}

Color playerColor(uint32_t ownerId) {
    switch ((ownerId - 1) % 6) {
        case 0: return Color{66, 135, 245, 255};  // Blue
        case 1: return Color{224, 79, 95, 255};   // Crimson
        case 2: return Color{235, 189, 52, 255};  // Gold
        case 3: return Color{168, 85, 247, 255};  // Purple
        case 4: return Color{45, 212, 191, 255};  // Teal
        default: return Color{249, 115, 22, 255}; // Orange
    }
}

Color terrainColor(TerrainType t) {
    switch (t) {
        case TerrainType::Grass:    return Color{102, 173, 94, 255};
        case TerrainType::Plains:   return Color{186, 178, 102, 255};
        case TerrainType::Forest:   return Color{54, 117, 64, 255};
        case TerrainType::Hills:    return Color{138, 126, 107, 255};
        case TerrainType::Water:    return Color{47, 107, 168, 255};
        case TerrainType::Mountain: return Color{82, 88, 99, 255};
        default: return DARKGRAY;
    }
}

void drawGoldIcon(float cx, float cy) {
    DrawCircle(static_cast<int>(cx), static_cast<int>(cy), 8.0f, Color{230, 180, 40, 255});
    DrawCircleLines(static_cast<int>(cx), static_cast<int>(cy), 8.0f, Color{255, 232, 120, 255});
    DrawCircle(static_cast<int>(cx - 2), static_cast<int>(cy - 2), 2.5f, Color{255, 245, 190, 220});
}

void drawWoodIcon(float cx, float cy) {
    DrawRectangle(static_cast<int>(cx - 2), static_cast<int>(cy + 2), 4, 6, Color{110, 72, 38, 255});
    DrawTriangle(Vector2{cx - 7, cy + 3}, Vector2{cx + 7, cy + 3}, Vector2{cx, cy - 6}, Color{34, 139, 64, 255});
    DrawTriangle(Vector2{cx - 5, cy - 1}, Vector2{cx + 5, cy - 1}, Vector2{cx, cy - 10}, Color{56, 178, 86, 255});
}

void drawBuildingIcon(float cx, float cy, BuildingType b) {
    if (b == BuildingType::Library) {
        DrawRectangle(static_cast<int>(cx - 8), static_cast<int>(cy - 5), 16, 12, Color{55, 130, 195, 255});
        DrawTriangle(Vector2{cx - 10, cy - 5}, Vector2{cx + 10, cy - 5}, Vector2{cx, cy - 13}, Color{95, 185, 245, 255});
        DrawText("L", static_cast<int>(cx - 3), static_cast<int>(cy - 4), 10, RAYWHITE);
    } else if (b == BuildingType::Academy) {
        DrawRectangle(static_cast<int>(cx - 9), static_cast<int>(cy - 4), 18, 12, Color{70, 95, 165, 255});
        DrawCircle(static_cast<int>(cx), static_cast<int>(cy - 5), 7.5f, GOLD);
        DrawText("A", static_cast<int>(cx - 3), static_cast<int>(cy - 3), 10, RAYWHITE);
    }
}

void drawIronIcon(float cx, float cy) {
    DrawCircle(static_cast<int>(cx - 3), static_cast<int>(cy + 2), 5.0f, Color{72, 78, 90, 255});
    DrawCircle(static_cast<int>(cx + 3), static_cast<int>(cy + 2), 4.5f, Color{60, 66, 76, 255});
    DrawCircle(static_cast<int>(cx), static_cast<int>(cy - 2), 5.0f, Color{92, 100, 115, 255});
    DrawRectangle(static_cast<int>(cx - 4), static_cast<int>(cy - 1), 2, 2, Color{185, 218, 250, 255});
    DrawRectangle(static_cast<int>(cx + 1), static_cast<int>(cy - 4), 2, 2, Color{210, 235, 255, 255});
}

std::string productionButtonLabel(ProductionType p, int32_t buildersBuilt) {
    return std::string(productionName(p)) + " (" + std::to_string(productionCost(p, buildersBuilt)) + "P)";
}

struct ProductionInfo {
    std::string title;
    std::string stats;
    std::string desc1;
    std::string desc2;
};

ProductionInfo getProductionInfo(ProductionType p, int32_t buildersBuilt) {
    ProductionCostSpec sp = productionSpec(p, buildersBuilt);
    switch (p) {
        case ProductionType::Builder:
            return {"Builder  (" + std::to_string(sp.prod) + "P | " + std::to_string(sp.gold) + "G)",
                    "HP: 60 | BUILDS: 2 | MOV: 2  (Cost scales)",
                    "Builds Wood/Iron harvesters (E) in borders.",
                    "Requires Woodworking (Wood) / Mining (Iron)."};
        case ProductionType::Constructor:
            return {"Constructor  (12P | 6G, 2W)",
                    "HP: 60 | BUILDS: 2 | MOV: 2",
                    "Builds Library (+2 Sci/t) & Academy (+4 Sci/t).",
                    "Constructs science buildings inside city borders."};
        case ProductionType::Warrior:
            return {"Warrior  (15P | 5G)", "HP: 100 | ATK: 25 | RNG: 1 | MOV: 2",
                    "Balanced melee infantry.", "Upgrades to Swordsman with Swordsmanship."};
        case ProductionType::Swordsman:
            return {"Swordsman  (18P | 8G, 5Fe)", "HP: 120 | ATK: 35 | RNG: 1 | MOV: 2",
                    "Upgraded heavy melee infantry.", "High attack power; crushes early units."};
        case ProductionType::Archer:
            return {"Archer  (18P | 8G, 5W)", "HP: 80 | ATK: 22 | RNG: 2 | MOV: 2",
                    "Ranged unit firing up to 2 tiles away.", "Upgrades to Crossbowman with Fletching."};
        case ProductionType::Crossbowman:
            return {"Crossbowman  (22P | 10G, 6W)", "HP: 100 | ATK: 32 | RNG: 2 | MOV: 2",
                    "Upgraded ranged sharpshooter (Range 2).", "Heavy bolts with no counter-attack at range 2."};
        case ProductionType::Defender:
            return {"Defender  (20P | 10G, 5Fe)", "HP: 140 | ATK: 18 (+12 Def) | RNG: 1 | MOV: 2",
                    "Armored garrison & frontline guard.", "Upgrades to Knight with Bastion Craft."};
        case ProductionType::Knight:
            return {"Knight  (26P | 14G, 8Fe)", "HP: 160 | ATK: 28 (+14 Def) | RNG: 1 | MOV: 3",
                    "Fast armored shock & defense unit.", "3 Movement and +14 defense strength."};
        case ProductionType::Settler:
            return {"Settler  (25P | 15G, 5W)", "HP: 100 | ATK: 0 | RNG: 0 | MOV: 2",
                    "Civilian unit that founds a new city (F).", "Consumed on founding; min 3 tiles apart."};
        case ProductionType::Monument:
            return {"Monument  (20P | 10G)", "Instant: +10 Culture",
                    "Civic landmark boosting empire score.", "Completes once, then resumes training."};
        default:
            return {"None", "", "", ""};
    }
}

bool drawButton(Rectangle rect, const char* label, Color bg, Color hoverBg, AudioManager& audio, bool enabled = true) {
    Vector2 mouse = GetMousePosition();
    bool hovered = enabled && CheckCollisionPointRec(mouse, rect);
    Color c = !enabled ? Color{60, 64, 72, 255} : (hovered ? hoverBg : bg);
    DrawRectangleRounded(rect, 0.2f, 6, c);
    DrawRectangleRoundedLinesEx(rect, 0.2f, 6, 1.5f, enabled ? Color{140, 150, 168, 255} : Color{80, 84, 92, 255});
    int fontSize = 15;
    int tw = MeasureText(label, fontSize);
    DrawText(label,
             static_cast<int>(rect.x + (rect.width - tw) * 0.5f),
             static_cast<int>(rect.y + (rect.height - fontSize) * 0.5f),
             fontSize,
             enabled ? RAYWHITE : GRAY);
    if (hovered && IsMouseButtonPressed(MOUSE_BUTTON_LEFT)) {
        audio.playClick();
        return true;
    }
    return false;
}

void drawProgressBar(Rectangle rect, int32_t current, int32_t total, Color fillColor, const std::string& overlayText) {
    float ratio = (total > 0) ? std::clamp(static_cast<float>(current) / static_cast<float>(total), 0.0f, 1.0f) : 0.0f;
    DrawRectangleRounded(rect, 0.25f, 4, Color{18, 22, 28, 255});
    if (ratio > 0.0f) {
        Rectangle fill{rect.x, rect.y, rect.width * ratio, rect.height};
        DrawRectangleRounded(fill, 0.25f, 4, fillColor);
    }
    DrawRectangleRoundedLinesEx(rect, 0.25f, 4, 1.0f, Color{85, 96, 114, 255});
    if (!overlayText.empty()) {
        int fs = 13;
        int tw = MeasureText(overlayText.c_str(), fs);
        DrawText(overlayText.c_str(),
                 static_cast<int>(rect.x + (rect.width - tw) * 0.5f),
                 static_cast<int>(rect.y + (rect.height - fs) * 0.5f),
                 fs, RAYWHITE);
    }
}

void handleTextInput(std::string& value, size_t maxLen, bool digitsOnly) {
    int ch = GetCharPressed();
    while (ch > 0) {
        bool valid = digitsOnly ? (ch >= '0' && ch <= '9') : (ch >= 32 && ch <= 125);
        if (valid && value.size() < maxLen) {
            value.push_back(static_cast<char>(ch));
        }
        ch = GetCharPressed();
    }
    if (IsKeyPressed(KEY_BACKSPACE) && !value.empty()) {
        value.pop_back();
    }
}

void drawTextField(Rectangle rect, const char* label, const std::string& value, bool focused) {
    DrawText(label, static_cast<int>(rect.x), static_cast<int>(rect.y - 22), 15, LIGHTGRAY);
    DrawRectangleRounded(rect, 0.18f, 6, Color{20, 24, 32, 255});
    DrawRectangleRoundedLinesEx(rect, 0.18f, 6, focused ? 2.0f : 1.2f,
                                focused ? GOLD : Color{90, 100, 118, 255});
    std::string display = value;
    if (focused && (static_cast<int>(GetTime() * 2.0) % 2 == 0)) {
        display += "_";
    }
    DrawText(display.c_str(), static_cast<int>(rect.x + 12), static_cast<int>(rect.y + 10), 18, RAYWHITE);
}

void drawArrowProjectile(Vector2 from, Vector2 to, float progress) {
    float px = from.x + (to.x - from.x) * progress;
    float py = from.y + (to.y - from.y) * progress;
    float dx = to.x - from.x;
    float dy = to.y - from.y;
    float len = std::sqrt(dx * dx + dy * dy);
    if (len < 0.001f) return;
    float ux = dx / len;
    float uy = dy / len;
    float nx = -uy;
    float ny = ux;

    // Slight parabolic arc for visual polish
    float arc = std::sin(progress * 3.14159265f) * 14.0f;
    Vector2 tip{px + ux * 10.0f, py + uy * 10.0f - arc};
    Vector2 tail{px - ux * 14.0f, py - uy * 14.0f - arc};

    DrawLineEx(tail, tip, 3.0f, Color{230, 195, 130, 255});
    Vector2 headLeft{tip.x - ux * 8.0f + nx * 4.5f, tip.y - uy * 8.0f + ny * 4.5f};
    Vector2 headRight{tip.x - ux * 8.0f - nx * 4.5f, tip.y - uy * 8.0f - ny * 4.5f};
    DrawTriangle(tip, headLeft, headRight, RAYWHITE);
    DrawTriangle(tip, headRight, headLeft, RAYWHITE);

    // Fletching at tail
    DrawLineEx(tail, Vector2{tail.x - ux * 4.0f + nx * 4.0f, tail.y - uy * 4.0f + ny * 4.0f}, 2.0f, Color{230, 75, 75, 255});
    DrawLineEx(tail, Vector2{tail.x - ux * 4.0f - nx * 4.0f, tail.y - uy * 4.0f - ny * 4.0f}, 2.0f, Color{230, 75, 75, 255});
}

void drawExplosionEffect(const ActiveExplosion& ex) {
    float t = std::clamp(ex.elapsed / ex.duration, 0.0f, 1.0f);
    float fade = 1.0f - t;
    float radius = 8.0f + t * 24.0f;

    DrawCircle(static_cast<int>(ex.pos.x), static_cast<int>(ex.pos.y), radius * 0.55f,
               Fade(Color{255, 230, 110, 255}, fade * 0.85f));
    DrawCircleLines(static_cast<int>(ex.pos.x), static_cast<int>(ex.pos.y), radius,
                    Fade(Color{255, 115, 40, 255}, fade));
    DrawCircleLines(static_cast<int>(ex.pos.x), static_cast<int>(ex.pos.y), radius * 0.78f,
                    Fade(Color{255, 200, 60, 255}, fade * 0.9f));

    constexpr int kSparks = 10;
    for (int i = 0; i < kSparks; ++i) {
        float ang = (2.0f * 3.14159265f * static_cast<float>(i)) / static_cast<float>(kSparks) + 0.25f;
        float dist = 6.0f + t * 28.0f;
        float sx = ex.pos.x + std::cos(ang) * dist;
        float sy = ex.pos.y + std::sin(ang) * dist;
        Color sc = (i % 2 == 0) ? Color{255, 195, 55, 255} : Color{245, 85, 45, 255};
        DrawCircle(static_cast<int>(sx), static_cast<int>(sy), std::max(1.5f, 3.8f * fade), Fade(sc, fade));
    }
}

void drawGuideCard(float x, float& y, float w, const char* heading, Color headingCol,
                   const std::vector<const char*>& lines) {
    const float padX = 14.0f;
    const float padY = 10.0f;
    const float lineH = 20.0f;
    const float cardH = padY * 2.0f + 22.0f + static_cast<float>(lines.size()) * lineH;
    Rectangle card{x, y, w, cardH};
    DrawRectangleRounded(card, 0.08f, 6, Color{19, 23, 30, 255});
    DrawRectangleRoundedLinesEx(card, 0.08f, 6, 1.0f, Color{50, 58, 72, 255});
    DrawText(heading, static_cast<int>(x + padX), static_cast<int>(y + padY), 15, headingCol);
    float ly = y + padY + 23.0f;
    for (const char* line : lines) {
        DrawText(line, static_cast<int>(x + padX), static_cast<int>(ly), 13, RAYWHITE);
        ly += lineH;
    }
    y += cardH + 10.0f;
}

} // namespace

int main(int argc, char* argv[]) {
    std::signal(SIGPIPE, SIG_IGN);

    std::string host = "127.0.0.1";
    std::string portStr = "7777";
    std::string name = "Player1";
    uint32_t token = 0;
    bool autoConnect = false;

    for (int i = 1; i < argc; ++i) {
        std::string arg = argv[i];
        if (arg == "--host" && i + 1 < argc) host = argv[++i];
        else if (arg == "--port" && i + 1 < argc) portStr = argv[++i];
        else if (arg == "--name" && i + 1 < argc) name = argv[++i];
        else if (arg == "--token" && i + 1 < argc) token = static_cast<uint32_t>(std::stoul(argv[++i]));
        else if (arg == "--autoconnect") autoConnect = true;
    }

    SetConfigFlags(FLAG_WINDOW_RESIZABLE | FLAG_MSAA_4X_HINT);
    InitWindow(1280, 800, "MidSeiers Cities");
    SetTargetFPS(60);

    AudioManager audio;
    audio.init();

    TcpConnection conn;
    GuiView view;
    ScreenState screen = ScreenState::Intro;
    int activeField = 0;
    int tutorialTab = 0;
    std::string introError;

    bool joined = false;
    bool hasSnapshot = false;
    uint32_t selectedUnitId = 0;
    uint32_t selectedCityId = 0;
    bool showTechTree = false;
    int cityCounter = 1;
    int32_t lastNotifiedTurn = 0;
    float chyronTimer = 0.0f;
    std::string chyronTitle;
    std::string chyronSub;
    std::map<uint32_t, std::pair<int32_t, int32_t>> lastUnitPositions;
    std::vector<ActiveAttackAnim> activeAnims;
    std::vector<ActiveExplosion> activeExplosions;

    std::vector<std::string> eventFeed;
    auto pushFeed = [&](const std::string& msg) {
        eventFeed.push_back(msg);
        if (eventFeed.size() > 14) eventFeed.erase(eventFeed.begin());
    };

    constexpr float TILE_SIZE = 64.0f;
    Camera2D cam{};
    cam.target = Vector2{view.width * TILE_SIZE * 0.5f, view.height * TILE_SIZE * 0.5f};
    cam.offset = Vector2{460.0f, 400.0f};
    cam.zoom = 1.0f;

    auto tryConnectAndJoin = [&]() {
        introError.clear();
        if (name.empty()) {
            introError = "Please enter a player name.";
            return;
        }
        uint16_t portNum = 7777;
        try {
            int p = std::stoi(portStr);
            if (p <= 0 || p > 65535) throw std::out_of_range("port");
            portNum = static_cast<uint16_t>(p);
        } catch (...) {
            introError = "Invalid port number (1-65535).";
            return;
        }

        conn.close();
        std::string err;
        if (!TcpConnection::connectTo(host, portNum, conn, err)) {
            introError = "Connection failed: " + err;
            return;
        }

        PacketWriter joinW(MsgType::JoinRequest);
        joinW.writeU32(PROTOCOL_VERSION);
        joinW.writeString(name);
        joinW.writeU32(token);
        if (!conn.sendBlocking(joinW.finalize())) {
            introError = "Failed to send JoinRequest.";
            conn.close();
            return;
        }

        view = GuiView{};
        joined = false;
        hasSnapshot = false;
        selectedUnitId = 0;
        selectedCityId = 0;
        showTechTree = false;
        lastNotifiedTurn = 0;
        chyronTimer = 0.0f;
        lastUnitPositions.clear();
        activeAnims.clear();
        activeExplosions.clear();
        eventFeed.clear();
        pushFeed("Connecting to " + host + ":" + portStr + "...");
        SetWindowTitle(("MidSeiers Cities - " + name).c_str());
        screen = ScreenState::Lobby;
    };

    if (autoConnect) {
        tryConnectAndJoin();
    }

    while (!WindowShouldClose()) {
        audio.update();
        const float dt = GetFrameTime();

        const int screenW = GetScreenWidth();
        const int screenH = GetScreenHeight();

        // Update active attack animations and explosions
        for (auto& anim : activeAnims) {
            anim.elapsed += dt;
            float impactTime = anim.isRanged ? (anim.duration * 0.72f) : (anim.duration * 0.50f);
            if (!anim.spawnedExplosion && anim.elapsed >= impactTime) {
                anim.spawnedExplosion = true;
                activeExplosions.push_back({anim.toWorld, 0.0f, 0.36f});
            }
        }
        activeAnims.erase(
            std::remove_if(activeAnims.begin(), activeAnims.end(),
                           [](const ActiveAttackAnim& a) { return a.elapsed >= a.duration; }),
            activeAnims.end());

        for (auto& ex : activeExplosions) {
            ex.elapsed += dt;
        }
        activeExplosions.erase(
            std::remove_if(activeExplosions.begin(), activeExplosions.end(),
                           [](const ActiveExplosion& e) { return e.elapsed >= e.duration; }),
            activeExplosions.end());

        // 1. Poll network when connected
        if (screen != ScreenState::Intro && conn.isOpen()) {
            struct pollfd pfd{conn.fd(), static_cast<short>(POLLIN | (conn.hasPendingWrites() ? POLLOUT : 0)), 0};
            if (::poll(&pfd, 1, 0) > 0) {
                if (pfd.revents & POLLIN) {
                    std::vector<std::vector<uint8_t>> payloads;
                    bool stillOpen = conn.readIncoming(payloads);
                    for (const auto& raw : payloads) {
                        PacketReader r(raw.data(), raw.size());
                        MsgType type = static_cast<MsgType>(r.readU8());
                        if (type == MsgType::JoinAccept) {
                            view.myId = r.readU32();
                            view.myToken = r.readU32();
                            view.width = r.readI32();
                            view.height = r.readI32();
                            joined = true;
                            cam.target = Vector2{view.width * TILE_SIZE * 0.5f, view.height * TILE_SIZE * 0.5f};
                            pushFeed("Joined as Player " + std::to_string(view.myId) +
                                     " (token=" + std::to_string(view.myToken) + ")");
                        } else if (type == MsgType::AttackEffect) {
                            ActiveAttackAnim anim;
                            anim.attackerId = r.readU32();
                            anim.attackerOwnerId = r.readU32();
                            anim.attackerType = static_cast<UnitType>(r.readU8());
                            int32_t fx = r.readI32();
                            int32_t fy = r.readI32();
                            int32_t tx = r.readI32();
                            int32_t ty = r.readI32();
                            anim.isRanged = r.readBool();
                            (void)r.readI32(); // damageDealt
                            anim.fromWorld = Vector2{fx * TILE_SIZE + TILE_SIZE * 0.5f, fy * TILE_SIZE + TILE_SIZE * 0.5f};
                            anim.toWorld = Vector2{tx * TILE_SIZE + TILE_SIZE * 0.5f, ty * TILE_SIZE + TILE_SIZE * 0.5f};
                            anim.duration = anim.isRanged ? 0.38f : 0.42f;
                            activeAnims.push_back(anim);
                        } else if (type == MsgType::GameSnapshot) {
                            bool wasFirst = !hasSnapshot;
                            parseSnapshot(r, view);
                            bool anyMoved = false;
                            std::map<uint32_t, std::pair<int32_t, int32_t>> nextPositions;
                            for (const auto& u : view.units) {
                                nextPositions[u.id] = {u.x, u.y};
                                auto it = lastUnitPositions.find(u.id);
                                if (it != lastUnitPositions.end() &&
                                    (it->second.first != u.x || it->second.second != u.y)) {
                                    anyMoved = true;
                                }
                            }
                            if (wasFirst) {
                                // Center camera on player's starting unit on first snapshot (helpful on Normal/Large maps)
                                for (const auto& u : view.units) {
                                    if (u.ownerId == view.myId) {
                                        cam.target = Vector2{u.x * TILE_SIZE + TILE_SIZE * 0.5f,
                                                             u.y * TILE_SIZE + TILE_SIZE * 0.5f};
                                        break;
                                    }
                                }
                            }
                            if (anyMoved && hasSnapshot) audio.playMarch();
                            lastUnitPositions = std::move(nextPositions);
                            if (!view.gameOver && view.turn != lastNotifiedTurn) {
                                lastNotifiedTurn = view.turn;
                                chyronTimer = 2.6f;
                                chyronTitle = "TURN " + std::to_string(view.turn);
                                bool myTurnNow = (view.turnMode == 1 || view.activePlayerId == view.myId);
                                if (myTurnNow) {
                                    chyronSub = "YOUR TURN - COMMAND YOUR EMPIRE";
                                } else {
                                    std::string activeName = "Player " + std::to_string(view.activePlayerId);
                                    for (const auto& pl : view.players) {
                                        if (pl.id == view.activePlayerId) { activeName = pl.name; break; }
                                    }
                                    chyronSub = activeName + "'S TURN";
                                }
                            }
                            hasSnapshot = true;
                            screen = view.gameOver ? ScreenState::GameOver : ScreenState::Playing;
                        } else if (type == MsgType::CommandResult) {
                            bool ok = r.readBool();
                            std::string msg = r.readString();
                            if (!ok) pushFeed("ERR: " + msg);
                        } else if (type == MsgType::EventLog) {
                            pushFeed(r.readString());
                        } else if (type == MsgType::GameOver) {
                            view.gameOver = true;
                            view.winnerId = r.readU32();
                            view.gameOverReason = r.readString();
                            pushFeed("GAME OVER: Winner ID " + std::to_string(view.winnerId) +
                                     " (" + view.gameOverReason + ")");
                            screen = ScreenState::GameOver;
                        }
                    }
                    if (!stillOpen) {
                        pushFeed("Disconnected from server.");
                        conn.close();
                    }
                }
                if (conn.isOpen() && conn.hasPendingWrites()) {
                    conn.flushWrites();
                }
            }
        }

        // =========================================================
        // SCREEN 1: INTRO SCREEN
        // =========================================================
        if (screen == ScreenState::Intro) {
            const float margin = 24.0f;
            const float gap = 20.0f;
            const float totalW = std::min(1180.0f, static_cast<float>(screenW) - margin * 2.0f);
            const float totalH = std::min(670.0f, static_cast<float>(screenH) - margin * 2.0f);
            const float ox = (screenW - totalW) * 0.5f;
            const float oy = (screenH - totalH) * 0.5f;

            const float leftW = std::clamp(totalW * 0.36f, 350.0f, 430.0f);
            const float rightW = totalW - leftW - gap;
            const float rx = ox + leftW + gap;

            Rectangle nameBox{ox + 26, oy + 124, leftW - 52, 40};
            Rectangle hostBox{ox + 26, oy + 198, leftW - 166, 40};
            Rectangle portBox{ox + leftW - 126, oy + 198, 100, 40};

            if (IsMouseButtonPressed(MOUSE_BUTTON_LEFT)) {
                Vector2 m = GetMousePosition();
                if (CheckCollisionPointRec(m, nameBox)) activeField = 0;
                else if (CheckCollisionPointRec(m, hostBox)) activeField = 1;
                else if (CheckCollisionPointRec(m, portBox)) activeField = 2;
            }
            if (IsKeyPressed(KEY_TAB)) {
                activeField = (activeField + 1) % 3;
            }

            if (activeField == 0) handleTextInput(name, 20, false);
            else if (activeField == 1) handleTextInput(host, 64, false);
            else if (activeField == 2) handleTextInput(portStr, 5, true);

            if (IsKeyPressed(KEY_ENTER)) {
                audio.playClick();
                tryConnectAndJoin();
            }

            BeginDrawing();
            ClearBackground(Color{15, 19, 26, 255});

            for (int gx = 0; gx < screenW; gx += 64) {
                DrawLine(gx, 0, gx, screenH, Color{24, 30, 40, 255});
            }
            for (int gy = 0; gy < screenH; gy += 64) {
                DrawLine(0, gy, screenW, gy, Color{24, 30, 40, 255});
            }

            // Left Panel: Title, Connection Form, and Controls Reference
            Rectangle leftCard{ox, oy, leftW, totalH};
            DrawRectangleRounded(leftCard, 0.03f, 8, Color{25, 30, 40, 248});
            DrawRectangleRoundedLinesEx(leftCard, 0.03f, 8, 2.0f, Color{70, 82, 105, 255});

            const char* title = "MIDSEIERS CITIES";
            int tw = MeasureText(title, 30);
            DrawText(title, static_cast<int>(ox + (leftW - tw) * 0.5f), static_cast<int>(oy + 22), 30, GOLD);

            const char* subtitle = "Multiplayer Turn-Based 4X Strategy";
            int sw = MeasureText(subtitle, 15);
            DrawText(subtitle, static_cast<int>(ox + (leftW - sw) * 0.5f), static_cast<int>(oy + 58), 15, LIGHTGRAY);
            DrawLine(static_cast<int>(ox + 26), static_cast<int>(oy + 88),
                     static_cast<int>(ox + leftW - 26), static_cast<int>(oy + 88), Color{50, 58, 72, 255});

            drawTextField(nameBox, "Commander Name", name, activeField == 0);
            drawTextField(hostBox, "Server Host", host, activeField == 1);
            drawTextField(portBox, "Port", portStr, activeField == 2);

            if (!introError.empty()) {
                DrawText(introError.c_str(), static_cast<int>(ox + 26), static_cast<int>(oy + 250), 14, Color{240, 95, 95, 255});
            }

            if (drawButton(Rectangle{ox + 26, oy + 276, leftW - 52, 46},
                           "Connect & Join Match (Enter)",
                           Color{41, 110, 185, 255}, Color{58, 136, 222, 255}, audio)) {
                tryConnectAndJoin();
            }

            // Quick Controls Box
            Rectangle ctrlBox{ox + 26, oy + 340, leftW - 52, totalH - 364};
            DrawRectangleRounded(ctrlBox, 0.05f, 6, Color{19, 23, 30, 255});
            DrawRectangleRoundedLinesEx(ctrlBox, 0.05f, 6, 1.0f, Color{52, 60, 74, 255});
            DrawText("CONTROLS", static_cast<int>(ctrlBox.x + 14), static_cast<int>(ctrlBox.y + 12), 15, SKYBLUE);

            struct KeyRow { const char* key; const char* desc; };
            const KeyRow keyRows[] = {
                {"Left-Click",   "Select unit/city, move, or attack"},
                {"Hover Enemy",  "Preview damage & terrain mods"},
                {"WASD / R-Drag","Pan camera across the map"},
                {"Mouse Wheel",  "Zoom map in / out"},
                {"F",            "Found City (Settler)"},
                {"E",            "Harvest (Builder) / Library (Constr.)"},
                {"R",            "Build Academy (Constructor)"},
                {"T",            "Open / Close Technology Tree"},
                {"Space",        "End your turn"}
            };
            float ky = ctrlBox.y + 38.0f;
            for (const auto& kr : keyRows) {
                if (ky + 18.0f > ctrlBox.y + ctrlBox.height - 6.0f) break;
                DrawText(kr.key, static_cast<int>(ctrlBox.x + 14), static_cast<int>(ky), 13, GOLD);
                DrawText(kr.desc, static_cast<int>(ctrlBox.x + 124), static_cast<int>(ky), 13, RAYWHITE);
                ky += 24.0f;
            }

            // Right Panel: Interactive Tabbed Commander's Guide
            Rectangle rightCard{rx, oy, rightW, totalH};
            DrawRectangleRounded(rightCard, 0.03f, 8, Color{25, 30, 40, 248});
            DrawRectangleRoundedLinesEx(rightCard, 0.03f, 8, 2.0f, Color{70, 82, 105, 255});

            DrawText("HOW TO PLAY - COMMANDER'S GUIDE", static_cast<int>(rx + 22), static_cast<int>(oy + 20), 21, GOLD);
            DrawText("Select a category below to review game mechanics, units, combat, and technologies.",
                     static_cast<int>(rx + 22), static_cast<int>(oy + 48), 13, LIGHTGRAY);

            const char* tabLabels[4] = {
                "Basics & Economy",
                "Units & Upgrades",
                "Combat & Terrain",
                "Tech & Buildings"
            };
            const float tabGap = 8.0f;
            const float tabAreaW = rightW - 44.0f;
            const float tabW = (tabAreaW - tabGap * 3.0f) / 4.0f;
            for (int t = 0; t < 4; ++t) {
                Rectangle tRect{rx + 22.0f + t * (tabW + tabGap), oy + 74.0f, tabW, 34.0f};
                bool isSel = (tutorialTab == t);
                Color bg = isSel ? Color{48, 86, 138, 255} : Color{32, 38, 50, 255};
                Color hov = isSel ? Color{56, 102, 162, 255} : Color{44, 54, 72, 255};
                if (drawButton(tRect, tabLabels[t], bg, hov, audio)) {
                    tutorialTab = t;
                }
                if (isSel) {
                    DrawRectangleRoundedLinesEx(tRect, 0.2f, 6, 2.0f, GOLD);
                }
            }

            float gy = oy + 122.0f;
            const float gx = rx + 22.0f;
            const float gw = rightW - 44.0f;

            if (tutorialTab == 0) {
                drawGuideCard(gx, gy, gw, "Victory Conditions & Scoring", GOLD, {
                    "- Domination Victory: Eliminate every rival empire (all enemy cities and units).",
                    "- Score Victory: Hold the highest Score when the match turn limit is reached.",
                    "- Score = Cities (10 + 5 x Pop) + Units (4 each) + Total Science + Total Culture."
                });
                drawGuideCard(gx, gy, gw, "Starting Out & Growing Cities", SKYBLUE, {
                    "- You start with 1 Settler (S) and 1 Warrior (W). Press F with Settler to found a city.",
                    "- Cities must be placed at least 3 tiles apart from any existing city.",
                    "- Each city yields Food (2+Pop), Prod (3+2xPop), Gold (3+Pop), Sci (2+Pop), +1 Cul.",
                    "- Reaching 10 x Pop Food grows Population and expands borders (radius 1 to 3 tiles)."
                });
                drawGuideCard(gx, gy, gw, "Resources & Empire Economy", Color{140, 230, 155, 255}, {
                    "- Wood (Forest) and Iron (Hills/deposits) must be inside your borders to harvest.",
                    "- Move a Builder (B) onto a resource tile and press E to build a Harvester (+2/t, +1G).",
                    "- Harvesting Wood requires Woodworking tech; harvesting Iron requires Mining tech.",
                    "- Click an owned city to queue units or a Monument (+10 Culture)."
                });
                drawGuideCard(gx, gy, gw, "Fog of War & Turn Flow", Color{215, 190, 250, 255}, {
                    "- Units and cities reveal tiles within a 2-tile radius; explored tiles stay dimmed.",
                    "- Friendly units with movement left glow yellow so you can spot unmoved units."
                });
            } else if (tutorialTab == 1) {
                drawGuideCard(gx, gy, gw, "Civilian & Support Units", GOLD, {
                    "- Settler (S) [100 HP | 2 MP]: Founds a new city (F). Consumed on use.",
                    "- Builder (B) [60 HP | 2 MP | 2 Builds]: Builds Wood/Iron harvesters (E) in borders.",
                    "  Expended after 2 builds; production & gold cost scale with each Builder trained.",
                    "- Constructor (C) [60 HP | 2 MP | 2 Builds]: Builds Libraries (E) & Academies (R)."
                });
                drawGuideCard(gx, gy, gw, "Combat Units (Base Tier)", SKYBLUE, {
                    "- Warrior (W) [100 HP | 25 ATK | Rng 1 | 2 MP]: Reliable melee infantry.",
                    "- Archer (A) [80 HP | 22 ATK | Rng 2 | 2 MP]: Fires arrows at range 2 (no counter).",
                    "- Defender (D) [140 HP | 18 ATK (+12 Def) | Rng 1 | 2 MP]: Armored city guard."
                });
                drawGuideCard(gx, gy, gw, "Tech-Upgraded Military Units (Auto-Upgrade)", Color{140, 230, 155, 255}, {
                    "- Swordsman (Sw) [120 HP | 35 ATK | Rng 1 | 2 MP]: Unlocked via Swordsmanship.",
                    "- Crossbowman (Xb) [100 HP | 32 ATK | Rng 2 | 2 MP]: Unlocked via Fletching.",
                    "- Knight (K) [160 HP | 28 ATK (+14 Def) | Rng 1 | 3 MP]: Unlocked via Bastion Craft.",
                    "- Finishing a military tech automatically upgrades all existing units & city queues!"
                });
                drawGuideCard(gx, gy, gw, "Healing & Production Tooltips", Color{215, 190, 250, 255}, {
                    "- Damaged units ending a turn inside a friendly city automatically heal +15 HP/turn.",
                    "- Hover over any city production button in-game to see its stats & resource costs."
                });
            } else if (tutorialTab == 2) {
                drawGuideCard(gx, gy, gw, "Terrain & Movement Costs", GOLD, {
                    "- Grassland & Plains: 1 MP (open ground; most units can move 2 tiles per turn).",
                    "- Forest & Hills: 2 MP (rough terrain; slows standard units to 1 tile per turn).",
                    "- Water & Mountains: Impassable (world gen guarantees all players can reach each other)."
                });
                drawGuideCard(gx, gy, gw, "Melee Terrain Modifiers", SKYBLUE, {
                    "- Attacking FROM Forest or Hills grants +6 melee attack advantage.",
                    "- Attacking INTO Forest or Hills suffers a -6 melee attack penalty.",
                    "- Attacking from Forest/Hills into Forest/Hills balances out to neutral (0).",
                    "- Ranged units (Archer / Crossbowman) ignore melee terrain modifiers."
                });
                drawGuideCard(gx, gy, gw, "Damage Preview & Ranged Attacks", Color{140, 230, 155, 255}, {
                    "- Select a unit and hover an enemy unit or city in range to preview exact damage",
                    "  dealt, counter-damage received, terrain modifiers, and [KILL] / [BREACH] alerts.",
                    "- Ranged attacks from 2 tiles away deal damage without receiving counter-damage."
                });
                drawGuideCard(gx, gy, gw, "City Sieges & Capture", Color{245, 130, 115, 255}, {
                    "- Cities have 100 HP (Defense = 18 + 2 x Pop) and regenerate +10 HP each turn.",
                    "- Enemy units cannot walk onto a city until its HP is depleted to 0.",
                    "- Melee attacks dropping a city to 0 HP capture it at 50 HP; ranged breaches to 0 HP."
                });
            } else {
                drawGuideCard(gx, gy, gw, "Science & Technology Tree [T]", GOLD, {
                    "- Press T (or click the top-right Tech button) to open the Tech Tree at any time.",
                    "- Science comes from cities (2 + Pop/turn) and Constructor science buildings.",
                    "- Research one active tech at a time; progress carries forward every turn."
                });
                drawGuideCard(gx, gy, gw, "All 6 Technologies (3 Tiers)", SKYBLUE, {
                    "- Tier 1 | Woodworking (12 Sci): Unlocks Wood harvesting (Lumber Camp).",
                    "- Tier 1 | Mining (15 Sci): Unlocks Iron harvesting (Iron Mine).",
                    "- Tier 2 | Fletching (22 Sci, req. Woodworking): Upgrades Archers -> Crossbowmen.",
                    "- Tier 2 | Scholarship (25 Sci, req. Woodworking): Unlocks Academy (+4 Sci/turn).",
                    "- Tier 2 | Swordsmanship (22 Sci, req. Mining): Upgrades Warriors -> Swordsmen.",
                    "- Tier 3 | Bastion Craft (28 Sci, req. Swordsmanship): Upgrades Defenders -> Knights."
                });
                drawGuideCard(gx, gy, gw, "Science Buildings & Monuments", Color{140, 230, 155, 255}, {
                    "- Library (Constructor, E): +2 Science & +1 Gold/turn on an open owned tile.",
                    "- Academy (Constructor, R, req. Scholarship): +4 Science & +1 Culture/turn.",
                    "- Buildings cannot be placed on city centers or tiles that already have a building.",
                    "- Monument (City Production, 20P / 10G): Instant +10 Culture toward Score Victory."
                });
            }

            // Icon Legend Strip at bottom of Right Panel
            Rectangle legendRect{gx, oy + totalH - 46.0f, gw, 32.0f};
            DrawRectangleRounded(legendRect, 0.2f, 6, Color{19, 23, 30, 255});
            DrawRectangleRoundedLinesEx(legendRect, 0.2f, 6, 1.0f, Color{50, 58, 72, 255});
            float lx = legendRect.x + 14.0f;
            float ly = legendRect.y + 16.0f;
            DrawText("Map Icons:", static_cast<int>(lx), static_cast<int>(legendRect.y + 9), 13, LIGHTGRAY);
            lx += 82.0f;
            drawGoldIcon(lx, ly);
            DrawText("Gold", static_cast<int>(lx + 14), static_cast<int>(legendRect.y + 9), 13, Color{255, 225, 110, 255});
            lx += 66.0f;
            drawWoodIcon(lx, ly + 1.0f);
            DrawText("Wood", static_cast<int>(lx + 14), static_cast<int>(legendRect.y + 9), 13, Color{135, 225, 145, 255});
            lx += 70.0f;
            drawIronIcon(lx, ly);
            DrawText("Iron", static_cast<int>(lx + 14), static_cast<int>(legendRect.y + 9), 13, Color{185, 218, 250, 255});
            lx += 64.0f;
            drawBuildingIcon(lx, ly + 1.0f, BuildingType::Library);
            DrawText("Library", static_cast<int>(lx + 15), static_cast<int>(legendRect.y + 9), 13, SKYBLUE);
            lx += 84.0f;
            drawBuildingIcon(lx, ly + 1.0f, BuildingType::Academy);
            DrawText("Academy", static_cast<int>(lx + 15), static_cast<int>(legendRect.y + 9), 13, GOLD);
            lx += 94.0f;
            DrawCircle(static_cast<int>(lx), static_cast<int>(ly), 7.0f, Fade(YELLOW, 0.45f));
            DrawCircleLines(static_cast<int>(lx), static_cast<int>(ly), 7.0f, YELLOW);
            DrawText("Moves Left", static_cast<int>(lx + 13), static_cast<int>(legendRect.y + 9), 13, YELLOW);

            EndDrawing();
            continue;
        }

        // =========================================================
        // SCREEN 2: LOBBY / WAITING FOR PLAYERS
        // =========================================================
        if (screen == ScreenState::Lobby) {
            BeginDrawing();
            ClearBackground(Color{18, 22, 28, 255});

            const char* waitTitle = joined ? "Connected to Lobby" : "Connecting to Server...";
            int wt = MeasureText(waitTitle, 30);
            DrawText(waitTitle, (screenW - wt) / 2, screenH / 2 - 50, 30, GOLD);

            const char* waitSub = "Waiting for all players to join and the match to begin...";
            int ws = MeasureText(waitSub, 18);
            DrawText(waitSub, (screenW - ws) / 2, screenH / 2 - 6, 18, LIGHTGRAY);

            if (drawButton(Rectangle{(screenW - 220) * 0.5f, screenH * 0.5f + 44.0f, 220, 42},
                           "Cancel & Back",
                           Color{120, 52, 58, 255}, Color{155, 68, 76, 255}, audio)) {
                conn.close();
                screen = ScreenState::Intro;
            }
            EndDrawing();
            continue;
        }

        // =========================================================
        // SCREEN 3 & 4: PLAYING MAP + HUD (and GAME OVER WIN SCREEN)
        // =========================================================
        const float topBarH = 52.0f;
        const float sidebarW = 330.0f;
        Rectangle mapArea{0.0f, topBarH, static_cast<float>(screenW) - sidebarW, static_cast<float>(screenH) - topBarH};
        cam.offset = Vector2{mapArea.width * 0.5f, topBarH + mapArea.height * 0.5f};

        if (screen == ScreenState::Playing && IsKeyPressed(KEY_T)) {
            showTechTree = !showTechTree;
            audio.playClick();
        }

        if (screen == ScreenState::Playing && !showTechTree) {
            float panSpeed = 420.0f * dt / cam.zoom;
            if (IsKeyDown(KEY_W) || IsKeyDown(KEY_UP)) cam.target.y -= panSpeed;
            if (IsKeyDown(KEY_S) || IsKeyDown(KEY_DOWN)) cam.target.y += panSpeed;
            if (IsKeyDown(KEY_A) || IsKeyDown(KEY_LEFT)) cam.target.x -= panSpeed;
            if (IsKeyDown(KEY_D) || IsKeyDown(KEY_RIGHT)) cam.target.x += panSpeed;
            if (IsMouseButtonDown(MOUSE_BUTTON_RIGHT)) {
                Vector2 delta = GetMouseDelta();
                cam.target.x -= delta.x / cam.zoom;
                cam.target.y -= delta.y / cam.zoom;
            }
            float wheel = GetMouseWheelMove();
            if (wheel != 0.0f && CheckCollisionPointRec(GetMousePosition(), mapArea)) {
                cam.zoom = std::clamp(cam.zoom + wheel * 0.12f, 0.22f, 2.2f);
            }
        }

        const bool isMyTurn = (screen == ScreenState::Playing) && joined && hasSnapshot && !view.gameOver &&
                              (view.turnMode == 1 || view.activePlayerId == view.myId);

        const GuiUnit* selUnit = nullptr;
        for (const auto& u : view.units) {
            if (u.id == selectedUnitId) { selUnit = &u; break; }
        }
        if (!selUnit) selectedUnitId = 0;

        const GuiCity* selCity = nullptr;
        for (const auto& c : view.cities) {
            if (c.id == selectedCityId) { selCity = &c; break; }
        }
        if (!selCity) selectedCityId = 0;

        int32_t hoverX = -1, hoverY = -1;
        if (hasSnapshot && CheckCollisionPointRec(GetMousePosition(), mapArea)) {
            Vector2 wp = GetScreenToWorld2D(GetMousePosition(), cam);
            if (wp.x >= 0 && wp.y >= 0) {
                int32_t tx = static_cast<int32_t>(wp.x / TILE_SIZE);
                int32_t ty = static_cast<int32_t>(wp.y / TILE_SIZE);
                if (tx >= 0 && tx < view.width && ty >= 0 && ty < view.height) {
                    hoverX = tx;
                    hoverY = ty;
                }
            }
        }

        if (screen == ScreenState::Playing && !showTechTree && hasSnapshot && IsMouseButtonPressed(MOUSE_BUTTON_LEFT) &&
            CheckCollisionPointRec(GetMousePosition(), mapArea) && hoverX >= 0) {
            bool issuedOrder = false;
            if (isMyTurn && selUnit && selUnit->ownerId == view.myId && selUnit->movesLeft > 0) {
                int32_t dist = std::max(std::abs(selUnit->x - hoverX), std::abs(selUnit->y - hoverY));
                int32_t maxRange = unitAttackRange(selUnit->type);

                const GuiUnit* targetEnemy = nullptr;
                const GuiUnit* targetFriend = nullptr;
                for (const auto& u : view.units) {
                    if (u.x == hoverX && u.y == hoverY) {
                        if (u.ownerId == view.myId) targetFriend = &u;
                        else targetEnemy = &u;
                    }
                }
                const GuiCity* targetEnemyCity = nullptr;
                for (const auto& c : view.cities) {
                    if (c.x == hoverX && c.y == hoverY && c.ownerId != view.myId) {
                        targetEnemyCity = &c;
                        break;
                    }
                }

                // Ranged or Melee attack on enemy unit or enemy city with HP > 0
                if ((targetEnemy || (targetEnemyCity && targetEnemyCity->hp > 0)) &&
                    maxRange > 0 && dist >= 1 && dist <= maxRange) {
                    PacketWriter w(MsgType::AttackUnit);
                    w.writeU32(selUnit->id);
                    w.writeI32(hoverX);
                    w.writeI32(hoverY);
                    conn.queuePacket(w.finalize());
                    audio.playClick();
                    issuedOrder = true;
                } else if (dist == 1 && !targetEnemy && !targetFriend) {
                    TerrainType tt = view.terrain[static_cast<size_t>(hoverY * view.width + hoverX)];
                    int32_t moveCost = terrainMoveCost(tt);
                    if (moveCost > 0 && selUnit->movesLeft >= moveCost) {
                        PacketWriter w(MsgType::MoveUnit);
                        w.writeU32(selUnit->id);
                        w.writeI32(hoverX);
                        w.writeI32(hoverY);
                        conn.queuePacket(w.finalize());
                        audio.playClick();
                        issuedOrder = true;
                    }
                }
            }

            if (!issuedOrder) {
                selectedUnitId = 0;
                selectedCityId = 0;
                for (const auto& u : view.units) {
                    if (u.x == hoverX && u.y == hoverY && u.ownerId == view.myId) {
                        selectedUnitId = u.id;
                        audio.playClick();
                        break;
                    }
                }
                if (selectedUnitId == 0) {
                    for (const auto& c : view.cities) {
                        if (c.x == hoverX && c.y == hoverY && c.ownerId == view.myId) {
                            selectedCityId = c.id;
                            audio.playClick();
                            break;
                        }
                    }
                }
            }
        }

        if (isMyTurn && selUnit && selUnit->ownerId == view.myId &&
            selUnit->type == UnitType::Builder && selUnit->movesLeft > 0 && selUnit->buildsLeft > 0 && IsKeyPressed(KEY_E)) {
            size_t uIdx = static_cast<size_t>(selUnit->y * view.width + selUnit->x);
            if (view.tileOwners[uIdx] == view.myId && view.resources[uIdx] != ResourceType::None && !view.developed[uIdx]) {
                PacketWriter w(MsgType::DevelopTile);
                w.writeU32(selUnit->id);
                conn.queuePacket(w.finalize());
                audio.playClick();
            }
        }
        if (isMyTurn && selUnit && selUnit->ownerId == view.myId &&
            selUnit->type == UnitType::Constructor && selUnit->movesLeft > 0 && selUnit->buildsLeft > 0) {
            size_t uIdx = static_cast<size_t>(selUnit->y * view.width + selUnit->x);
            bool onMyCity = false;
            for (const auto& c : view.cities) {
                if (c.x == selUnit->x && c.y == selUnit->y) { onMyCity = true; break; }
            }
            if (view.tileOwners[uIdx] == view.myId && !onMyCity && view.buildings[uIdx] == BuildingType::None) {
                if (IsKeyPressed(KEY_E)) {
                    PacketWriter w(MsgType::ConstructBuilding);
                    w.writeU32(selUnit->id);
                    w.writeU8(static_cast<uint8_t>(BuildingType::Library));
                    conn.queuePacket(w.finalize());
                    audio.playClick();
                } else if (IsKeyPressed(KEY_R)) {
                    PacketWriter w(MsgType::ConstructBuilding);
                    w.writeU32(selUnit->id);
                    w.writeU8(static_cast<uint8_t>(BuildingType::Academy));
                    conn.queuePacket(w.finalize());
                    audio.playClick();
                }
            }
        }
        if (isMyTurn && selUnit && selUnit->ownerId == view.myId &&
            selUnit->type == UnitType::Settler && IsKeyPressed(KEY_F)) {
            PacketWriter w(MsgType::FoundCity);
            w.writeU32(selUnit->id);
            w.writeString(name + "_City_" + std::to_string(cityCounter++));
            conn.queuePacket(w.finalize());
            audio.playClick();
        }
        if (isMyTurn && IsKeyPressed(KEY_SPACE)) {
            PacketWriter w(MsgType::EndTurn);
            conn.queuePacket(w.finalize());
            audio.playClick();
        }

        BeginDrawing();
        ClearBackground(Color{18, 22, 28, 255});

        BeginScissorMode(0, static_cast<int>(topBarH), static_cast<int>(mapArea.width), static_cast<int>(mapArea.height));
        BeginMode2D(cam);

        if (hasSnapshot) {
            for (int32_t y = 0; y < view.height; ++y) {
                for (int32_t x = 0; x < view.width; ++x) {
                    size_t idx = static_cast<size_t>(y * view.width + x);
                    VisibilityState vis = view.fog[idx];
                    Rectangle tileRect{x * TILE_SIZE, y * TILE_SIZE, TILE_SIZE, TILE_SIZE};

                    if (vis == VisibilityState::Unexplored) {
                        DrawRectangleRec(tileRect, Color{20, 24, 31, 255});
                        DrawRectangleLinesEx(tileRect, 1.0f, Color{30, 35, 44, 255});
                        continue;
                    }

                    Color base = terrainColor(view.terrain[idx]);
                    if (vis == VisibilityState::Explored) {
                        base = Color{
                            static_cast<unsigned char>(base.r * 0.45f),
                            static_cast<unsigned char>(base.g * 0.45f),
                            static_cast<unsigned char>(base.b * 0.45f),
                            255
                        };
                    }
                    DrawRectangleRec(tileRect, base);
                    DrawRectangleLinesEx(tileRect, 1.0f, Color{0, 0, 0, 50});

                    if (view.terrain[idx] == TerrainType::Hills) {
                        DrawTriangle(
                            Vector2{tileRect.x + 18, tileRect.y + 44},
                            Vector2{tileRect.x + 46, tileRect.y + 44},
                            Vector2{tileRect.x + 32, tileRect.y + 20},
                            Fade(DARKBROWN, 0.55f));
                    } else if (view.terrain[idx] == TerrainType::Forest) {
                        DrawCircle(static_cast<int>(tileRect.x + 24), static_cast<int>(tileRect.y + 34), 9.0f, Fade(DARKGREEN, 0.7f));
                        DrawCircle(static_cast<int>(tileRect.x + 40), static_cast<int>(tileRect.y + 30), 8.0f, Fade(DARKGREEN, 0.7f));
                    } else if (view.terrain[idx] == TerrainType::Mountain) {
                        DrawTriangle(
                            Vector2{tileRect.x + 10, tileRect.y + 52},
                            Vector2{tileRect.x + 54, tileRect.y + 52},
                            Vector2{tileRect.x + 32, tileRect.y + 12},
                            Color{54, 58, 66, 255});
                        DrawTriangle(
                            Vector2{tileRect.x + 24, tileRect.y + 26},
                            Vector2{tileRect.x + 40, tileRect.y + 26},
                            Vector2{tileRect.x + 32, tileRect.y + 12},
                            RAYWHITE);
                    }
                    if (view.resources[idx] == ResourceType::Wood) {
                        drawWoodIcon(tileRect.x + 15.0f, tileRect.y + 16.0f);
                        if (view.developed[idx]) {
                            DrawCircle(static_cast<int>(tileRect.x + 23), static_cast<int>(tileRect.y + 9), 3.5f, GOLD);
                        }
                    } else if (view.resources[idx] == ResourceType::Iron) {
                        drawIronIcon(tileRect.x + 15.0f, tileRect.y + 16.0f);
                        if (view.developed[idx]) {
                            DrawCircle(static_cast<int>(tileRect.x + 24), static_cast<int>(tileRect.y + 10), 3.5f, SKYBLUE);
                        }
                    }
                    if (view.buildings[idx] != BuildingType::None) {
                        drawBuildingIcon(tileRect.x + 48.0f, tileRect.y + 48.0f, view.buildings[idx]);
                    }

                    uint32_t owner = view.tileOwners[idx];
                    if (owner != 0) {
                        Color pc = playerColor(owner);
                        DrawRectangleRec(tileRect, Fade(pc, vis == VisibilityState::Visible ? 0.22f : 0.12f));
                        auto ownerAt = [&](int32_t nx, int32_t ny) -> uint32_t {
                            if (nx < 0 || nx >= view.width || ny < 0 || ny >= view.height) return 0;
                            size_t nIdx = static_cast<size_t>(ny * view.width + nx);
                            if (view.fog[nIdx] == VisibilityState::Unexplored) return 0;
                            return view.tileOwners[nIdx];
                        };
                        Color borderCol = Fade(pc, vis == VisibilityState::Visible ? 0.92f : 0.50f);
                        float thick = 3.0f;
                        if (ownerAt(x, y - 1) != owner) DrawLineEx({tileRect.x, tileRect.y + 1.5f}, {tileRect.x + TILE_SIZE, tileRect.y + 1.5f}, thick, borderCol);
                        if (ownerAt(x, y + 1) != owner) DrawLineEx({tileRect.x, tileRect.y + TILE_SIZE - 1.5f}, {tileRect.x + TILE_SIZE, tileRect.y + TILE_SIZE - 1.5f}, thick, borderCol);
                        if (ownerAt(x - 1, y) != owner) DrawLineEx({tileRect.x + 1.5f, tileRect.y}, {tileRect.x + 1.5f, tileRect.y + TILE_SIZE}, thick, borderCol);
                        if (ownerAt(x + 1, y) != owner) DrawLineEx({tileRect.x + TILE_SIZE - 1.5f, tileRect.y}, {tileRect.x + TILE_SIZE - 1.5f, tileRect.y + TILE_SIZE}, thick, borderCol);
                    }
                }
            }

            // Highlight reachable moves & ranged/melee attack targets (enemy units and enemy cities)
            if (isMyTurn && selUnit && selUnit->ownerId == view.myId && selUnit->movesLeft > 0) {
                int32_t maxRange = unitAttackRange(selUnit->type);
                for (int32_t dy = -std::max(1, maxRange); dy <= std::max(1, maxRange); ++dy) {
                    for (int32_t dx = -std::max(1, maxRange); dx <= std::max(1, maxRange); ++dx) {
                        if (dx == 0 && dy == 0) continue;
                        int32_t nx = selUnit->x + dx;
                        int32_t ny = selUnit->y + dy;
                        if (nx < 0 || nx >= view.width || ny < 0 || ny >= view.height) continue;
                        int32_t dist = std::max(std::abs(dx), std::abs(dy));

                        bool hasEnemyUnit = false;
                        for (const auto& u : view.units) {
                            if (u.x == nx && u.y == ny && u.ownerId != view.myId) {
                                hasEnemyUnit = true;
                                break;
                            }
                        }
                        bool hasEnemyCity = false;
                        for (const auto& c : view.cities) {
                            if (c.x == nx && c.y == ny && c.ownerId != view.myId && c.hp > 0) {
                                hasEnemyCity = true;
                                break;
                            }
                        }

                        Rectangle r{nx * TILE_SIZE + 2, ny * TILE_SIZE + 2, TILE_SIZE - 4, TILE_SIZE - 4};
                        if ((hasEnemyUnit || hasEnemyCity) && maxRange > 0 && dist <= maxRange) {
                            DrawRectangleLinesEx(r, 3.0f, Color{245, 90, 65, 240});
                        } else if (dist == 1) {
                            TerrainType tt = view.terrain[static_cast<size_t>(ny * view.width + nx)];
                            int32_t cost = terrainMoveCost(tt);
                            if (cost > 0) {
                                if (selUnit->movesLeft >= cost) {
                                    DrawRectangleLinesEx(r, 2.5f, Fade(GOLD, 0.85f));
                                } else {
                                    DrawRectangleLinesEx(r, 1.5f, Fade(Color{220, 90, 90, 255}, 0.55f));
                                }
                            }
                        }
                    }
                }
            }

            // Draw cities + HP bar + mini production bar
            for (const auto& c : view.cities) {
                float cx = c.x * TILE_SIZE + TILE_SIZE * 0.5f;
                float cy = c.y * TILE_SIZE + TILE_SIZE * 0.5f;
                Color pc = playerColor(c.ownerId);
                DrawRectangle(static_cast<int>(cx - 18), static_cast<int>(cy - 18), 36, 36, pc);
                DrawRectangleLinesEx(Rectangle{cx - 18, cy - 18, 36, 36},
                                     c.id == selectedCityId ? 3.0f : 2.0f,
                                     c.id == selectedCityId ? GOLD : RAYWHITE);
                DrawText(std::to_string(c.pop).c_str(), static_cast<int>(cx - 4), static_cast<int>(cy - 8), 16, RAYWHITE);

                // City HP bar above city
                float hpRatio = std::clamp(static_cast<float>(c.hp) / static_cast<float>(CITY_MAX_HP), 0.0f, 1.0f);
                Color hpCol = (hpRatio > 0.5f) ? Color{85, 225, 115, 255}
                              : (hpRatio > 0.25f ? Color{245, 195, 55, 255} : Color{235, 70, 70, 255});
                DrawRectangle(static_cast<int>(cx - 20), static_cast<int>(cy - 26), 40, 5, BLACK);
                DrawRectangle(static_cast<int>(cx - 20), static_cast<int>(cy - 26), static_cast<int>(40 * hpRatio), 5, hpCol);

                int nw = MeasureText(c.name.c_str(), 14);
                DrawRectangle(static_cast<int>(cx - nw * 0.5f - 4), static_cast<int>(cy + 20), nw + 8, 18, Color{15, 18, 24, 210});
                DrawText(c.name.c_str(), static_cast<int>(cx - nw * 0.5f), static_cast<int>(cy + 22), 14, RAYWHITE);

                if (c.ownerId == view.myId) {
                    int32_t myBuildersBuiltForBar = 0;
                    for (const auto& pl : view.players) if (pl.id == view.myId) myBuildersBuiltForBar = pl.buildersBuilt;
                    int32_t cost = productionCost(c.producing, myBuildersBuiltForBar);
                    float ratio = (cost > 0) ? std::clamp(static_cast<float>(c.productionStored) / static_cast<float>(cost), 0.0f, 1.0f) : 0.0f;
                    DrawRectangle(static_cast<int>(cx - 22), static_cast<int>(cy + 40), 44, 5, Color{15, 18, 24, 230});
                    DrawRectangle(static_cast<int>(cx - 22), static_cast<int>(cy + 40), static_cast<int>(44 * ratio), 5, ORANGE);
                }
            }

            // Draw units (with melee lunge offset if currently animating and partial yellow highlight when moves remain)
            std::map<uint32_t, bool> unitDrawn;
            for (const auto& u : view.units) {
                unitDrawn[u.id] = true;
                float ux = u.x * TILE_SIZE + TILE_SIZE * 0.5f;
                float uy = u.y * TILE_SIZE + TILE_SIZE * 0.5f;

                // Apply melee lunge-and-bounce animation offset
                for (const auto& anim : activeAnims) {
                    if (!anim.isRanged && anim.attackerId == u.id) {
                        float t = std::clamp(anim.elapsed / anim.duration, 0.0f, 1.0f);
                        float bounce = (t < 0.5f) ? (t * 2.0f) : ((1.0f - t) * 2.0f);
                        float lunge = bounce * 0.72f;
                        ux = anim.fromWorld.x + (anim.toWorld.x - anim.fromWorld.x) * lunge;
                        uy = anim.fromWorld.y + (anim.toWorld.y - anim.fromWorld.y) * lunge;
                        break;
                    }
                }

                Color pc = playerColor(u.ownerId);
                bool hasMovesHighlight = isMyTurn && u.ownerId == view.myId && u.movesLeft > 0;

                // Partial yellow highlight for units that still have movement points left this turn
                if (hasMovesHighlight) {
                    DrawCircle(static_cast<int>(ux), static_cast<int>(uy), 23.0f, Fade(YELLOW, 0.24f));
                    DrawCircleLines(static_cast<int>(ux), static_cast<int>(uy), 20.0f, Fade(YELLOW, 0.80f));
                }

                if (u.type == UnitType::Defender || u.type == UnitType::Knight) {
                    DrawRectangleRounded(Rectangle{ux - 16, uy - 16, 32, 32}, 0.35f, 4, pc);
                    if (hasMovesHighlight) {
                        DrawRectangleRounded(Rectangle{ux - 16, uy - 16, 32, 32}, 0.35f, 4, Fade(YELLOW, 0.22f));
                    }
                    Color ringCol = (u.id == selectedUnitId) ? GOLD : (u.type == UnitType::Knight ? Color{255, 215, 90, 255} : (hasMovesHighlight ? YELLOW : RAYWHITE));
                    DrawRectangleRoundedLinesEx(Rectangle{ux - 16, uy - 16, 32, 32}, 0.35f, 4,
                                                u.id == selectedUnitId ? 3.0f : 2.2f, ringCol);
                } else if (u.type == UnitType::Archer || u.type == UnitType::Crossbowman) {
                    DrawCircle(static_cast<int>(ux), static_cast<int>(uy), 15.0f, pc);
                    if (hasMovesHighlight) {
                        DrawCircle(static_cast<int>(ux), static_cast<int>(uy), 15.0f, Fade(YELLOW, 0.22f));
                    }
                    Color ringCol = (u.id == selectedUnitId) ? GOLD : (u.type == UnitType::Crossbowman ? SKYBLUE : Color{255, 220, 120, 255});
                    DrawCircleLines(static_cast<int>(ux), static_cast<int>(uy),
                                    u.id == selectedUnitId ? 21.0f : 16.5f, ringCol);
                } else {
                    DrawCircle(static_cast<int>(ux), static_cast<int>(uy), 16.0f, pc);
                    if (hasMovesHighlight) {
                        DrawCircle(static_cast<int>(ux), static_cast<int>(uy), 16.0f, Fade(YELLOW, 0.22f));
                    }
                    Color ringCol = (u.id == selectedUnitId) ? GOLD
                        : (u.type == UnitType::Swordsman ? Color{220, 235, 255, 255}
                           : (u.type == UnitType::Constructor ? SKYBLUE : (hasMovesHighlight ? YELLOW : RAYWHITE)));
                    DrawCircleLines(static_cast<int>(ux), static_cast<int>(uy),
                                    u.id == selectedUnitId ? 21.0f : 16.5f, ringCol);
                }

                const char* glyph = "W";
                if (u.type == UnitType::Settler) glyph = "S";
                else if (u.type == UnitType::Swordsman) glyph = "Sw";
                else if (u.type == UnitType::Archer) glyph = "A";
                else if (u.type == UnitType::Crossbowman) glyph = "Xb";
                else if (u.type == UnitType::Defender) glyph = "D";
                else if (u.type == UnitType::Knight) glyph = "K";
                else if (u.type == UnitType::Builder) glyph = "B";
                else if (u.type == UnitType::Constructor) glyph = "C";
                int gw = MeasureText(glyph, 15);
                DrawText(glyph, static_cast<int>(ux - gw * 0.5f), static_cast<int>(uy - 7), 15, RAYWHITE);

                float maxHp = static_cast<float>(unitMaxHp(u.type));
                float hpRatio = std::clamp(u.hp / maxHp, 0.0f, 1.0f);
                DrawRectangle(static_cast<int>(ux - 16), static_cast<int>(uy - 24), 32, 4, BLACK);
                DrawRectangle(static_cast<int>(ux - 16), static_cast<int>(uy - 24), static_cast<int>(32 * hpRatio), 4, GREEN);
            }

            // Draw ranged arrows and ghost melee lunges (if attacker died on impact)
            for (const auto& anim : activeAnims) {
                float t = std::clamp(anim.elapsed / anim.duration, 0.0f, 1.0f);
                if (anim.isRanged) {
                    if (t < 0.78f) {
                        drawArrowProjectile(anim.fromWorld, anim.toWorld, t / 0.78f);
                    }
                } else if (!unitDrawn[anim.attackerId]) {
                    float bounce = (t < 0.5f) ? (t * 2.0f) : ((1.0f - t) * 2.0f);
                    float lunge = bounce * 0.72f;
                    float gx = anim.fromWorld.x + (anim.toWorld.x - anim.fromWorld.x) * lunge;
                    float gy = anim.fromWorld.y + (anim.toWorld.y - anim.fromWorld.y) * lunge;
                    DrawCircle(static_cast<int>(gx), static_cast<int>(gy), 15.0f, Fade(playerColor(anim.attackerOwnerId), 1.0f - t));
                }
            }

            // Draw impact explosions
            for (const auto& ex : activeExplosions) {
                drawExplosionEffect(ex);
            }
        }

        EndMode2D();
        EndScissorMode();

        // Combat damage preview tooltip when hovering an attackable enemy unit or enemy city
        if (screen == ScreenState::Playing && isMyTurn && selUnit && selUnit->ownerId == view.myId &&
            selUnit->movesLeft > 0 && hoverX >= 0) {
            int32_t maxRange = unitAttackRange(selUnit->type);
            int32_t dist = std::max(std::abs(selUnit->x - hoverX), std::abs(selUnit->y - hoverY));
            if (maxRange > 0 && dist >= 1 && dist <= maxRange) {
                const GuiUnit* hoverEnemy = nullptr;
                for (const auto& u : view.units) {
                    if (u.x == hoverX && u.y == hoverY && u.ownerId != view.myId) {
                        hoverEnemy = &u;
                        break;
                    }
                }
                const GuiCity* hoverEnemyCity = nullptr;
                if (!hoverEnemy) {
                    for (const auto& c : view.cities) {
                        if (c.x == hoverX && c.y == hoverY && c.ownerId != view.myId && c.hp > 0) {
                            hoverEnemyCity = &c;
                            break;
                        }
                    }
                }

                if (hoverEnemy || hoverEnemyCity) {
                    TerrainType attT = view.terrain[static_cast<size_t>(selUnit->y * view.width + selUnit->x)];
                    TerrainType defT = view.terrain[static_cast<size_t>(hoverY * view.width + hoverX)];

                    CombatPreview cp = hoverEnemy
                        ? computeUnitCombat(selUnit->type, hoverEnemy->type, attT, defT, dist)
                        : computeCityCombat(selUnit->type, hoverEnemyCity->pop, attT, defT, dist);

                    std::string header = hoverEnemy
                        ? (std::string("Attack ") + unitTypeName(hoverEnemy->type) + " (HP " + std::to_string(hoverEnemy->hp) + ")")
                        : ("Siege " + hoverEnemyCity->name + " (HP " + std::to_string(hoverEnemyCity->hp) + ")");

                    int32_t targetHpAfter = (hoverEnemy ? hoverEnemy->hp : hoverEnemyCity->hp) - cp.attackerDeals;
                    int32_t selfHpAfter = selUnit->hp - cp.defenderDeals;

                    std::string enemyLine = "Enemy Takes: -" + std::to_string(cp.attackerDeals) + " HP" +
                                            (targetHpAfter <= 0 ? (hoverEnemy ? "  [KILL]" : "  [BREACH]") : "");
                    std::string selfLine = "You Receive: -" + std::to_string(cp.defenderDeals) + " HP" +
                                           (cp.defenderDeals == 0 ? "  (No counter)"
                                                                  : (selfHpAfter <= 0 ? "  [FATAL]" : ""));
                    std::string modLine;
                    if (cp.terrainMod > 0) modLine = "Terrain: +" + std::to_string(cp.terrainMod) + " (High/Cover advantage)";
                    else if (cp.terrainMod < 0) modLine = "Terrain: " + std::to_string(cp.terrainMod) + " (Into Forest/Hills)";

                    Vector2 mpos = GetMousePosition();
                    float tipW = 285.0f;
                    float tipH = modLine.empty() ? 86.0f : 106.0f;
                    float tipX = std::clamp(mpos.x + 18.0f, 10.0f, mapArea.width - tipW - 10.0f);
                    float tipY = std::clamp(mpos.y - tipH - 12.0f, topBarH + 10.0f, static_cast<float>(screenH) - tipH - 10.0f);

                    Rectangle tipRect{tipX, tipY, tipW, tipH};
                    DrawRectangleRounded(tipRect, 0.10f, 6, Color{16, 20, 28, 242});
                    DrawRectangleRoundedLinesEx(tipRect, 0.10f, 6, 1.8f, Color{245, 95, 70, 255});
                    DrawText(header.c_str(), static_cast<int>(tipX + 12), static_cast<int>(tipY + 10), 15, GOLD);
                    DrawText(enemyLine.c_str(), static_cast<int>(tipX + 12), static_cast<int>(tipY + 34), 14, Color{125, 235, 145, 255});
                    DrawText(selfLine.c_str(), static_cast<int>(tipX + 12), static_cast<int>(tipY + 56), 14,
                             cp.defenderDeals == 0 ? SKYBLUE : Color{245, 115, 100, 255});
                    if (!modLine.empty()) {
                        DrawText(modLine.c_str(), static_cast<int>(tipX + 12), static_cast<int>(tipY + 78), 13,
                                 cp.terrainMod > 0 ? Color{160, 235, 165, 255} : Color{245, 190, 110, 255});
                    }
                }
            }
        }

        // Top HUD Bar
        DrawRectangle(0, 0, screenW, static_cast<int>(topBarH), Color{28, 33, 43, 255});
        DrawLine(0, static_cast<int>(topBarH), screenW, static_cast<int>(topBarH), Color{58, 66, 82, 255});

        int32_t myScience = 0, myCulture = 0, myScore = 0, myGold = 0, myWood = 0, myIron = 0, myBuildersBuilt = 0;
        uint32_t myTechMask = 0;
        TechId myActiveTech = TechId::None;
        int32_t myActiveTechProg = 0;
        int32_t mySciPerTurn = 0;
        for (const auto& p : view.players) {
            if (p.id == view.myId) {
                myScience = p.science;
                myCulture = p.culture;
                myScore = p.score;
                myGold = p.gold;
                myWood = p.wood;
                myIron = p.iron;
                myBuildersBuilt = p.buildersBuilt;
                myTechMask = p.techMask;
                myActiveTech = p.activeTech;
                myActiveTechProg = p.activeTechProgress;
                mySciPerTurn = p.sciencePerTurn;
            }
        }
        int hx = 18;
        std::string turnSeg = "Turn " + std::to_string(view.turn) + "  |  Score: " + std::to_string(myScore) + "  |  ";
        DrawText(turnSeg.c_str(), hx, 17, 18, RAYWHITE);
        hx += MeasureText(turnSeg.c_str(), 18);

        drawGoldIcon(static_cast<float>(hx + 8), 26.0f);
        hx += 22;
        std::string gTxt = std::to_string(myGold) + "   ";
        DrawText(gTxt.c_str(), hx, 17, 18, Color{255, 225, 110, 255});
        hx += MeasureText(gTxt.c_str(), 18);

        drawWoodIcon(static_cast<float>(hx + 8), 28.0f);
        hx += 22;
        std::string wTxt = std::to_string(myWood) + "   ";
        DrawText(wTxt.c_str(), hx, 17, 18, Color{135, 225, 145, 255});
        hx += MeasureText(wTxt.c_str(), 18);

        drawIronIcon(static_cast<float>(hx + 8), 26.0f);
        hx += 22;
        std::string iTxt = std::to_string(myIron) + "  |  Sci: " + std::to_string(myScience) +
                           " (+" + std::to_string(mySciPerTurn) + "/t)  |  Cul: " + std::to_string(myCulture) + "  |  ";
        DrawText(iTxt.c_str(), hx, 17, 18, Color{185, 218, 250, 255});
        hx += MeasureText(iTxt.c_str(), 18);

        DrawText(isMyTurn ? "YOUR TURN" : "Waiting...", hx, 17, 18,
                 isMyTurn ? Color{120, 230, 140, 255} : LIGHTGRAY);

        std::string techBtnLbl = (myActiveTech != TechId::None)
            ? (std::string("Tech: ") + techName(myActiveTech) + " (" + std::to_string(myActiveTechProg) + "/" + std::to_string(techCost(myActiveTech)) + ") [T]")
            : "Tech Tree [T]";
        if (drawButton(Rectangle{static_cast<float>(screenW) - 295.0f, 8.0f, 280.0f, 36.0f},
                       techBtnLbl.c_str(), Color{42, 74, 118, 255}, Color{58, 102, 160, 255}, audio, screen == ScreenState::Playing)) {
            showTechTree = !showTechTree;
        }

        // Right Sidebar
        float sx = static_cast<float>(screenW) - sidebarW;
        DrawRectangle(static_cast<int>(sx), static_cast<int>(topBarH), static_cast<int>(sidebarW), screenH - static_cast<int>(topBarH), Color{24, 28, 36, 255});
        DrawLine(static_cast<int>(sx), static_cast<int>(topBarH), static_cast<int>(sx), screenH, Color{58, 66, 82, 255});

        float sy = topBarH + 16.0f;
        DrawText("Selection", static_cast<int>(sx + 16), static_cast<int>(sy), 18, SKYBLUE);
        sy += 24.0f;

        if (selUnit) {
            std::string utitle = std::string(unitTypeName(selUnit->type)) + " #" + std::to_string(selUnit->id);
            DrawText(utitle.c_str(), static_cast<int>(sx + 16), static_cast<int>(sy), 16, RAYWHITE);
            sy += 20.0f;
            std::string uinfo = "Pos (" + std::to_string(selUnit->x) + "," + std::to_string(selUnit->y) + ")  HP " +
                                std::to_string(selUnit->hp) + "  Moves " + std::to_string(selUnit->movesLeft);
            DrawText(uinfo.c_str(), static_cast<int>(sx + 16), static_cast<int>(sy), 14, LIGHTGRAY);
            sy += 22.0f;
            if (selUnit->type == UnitType::Archer || selUnit->type == UnitType::Crossbowman) {
                DrawText("Ranged (Range 2, no counter)", static_cast<int>(sx + 16), static_cast<int>(sy), 13, GOLD);
                sy += 18.0f;
            } else if (selUnit->type == UnitType::Defender || selUnit->type == UnitType::Knight) {
                DrawText(selUnit->type == UnitType::Knight ? "Knight (+14 Def, 3 MOV)" : "Defender (+12 Defense Strength)",
                         static_cast<int>(sx + 16), static_cast<int>(sy), 13, Color{140, 215, 255, 255});
                sy += 18.0f;
            } else if (selUnit->type == UnitType::Builder || selUnit->type == UnitType::Constructor) {
                int32_t maxB = (selUnit->type == UnitType::Constructor) ? CONSTRUCTOR_MAX_BUILDS : BUILDER_MAX_BUILDS;
                std::string binfo = "Builds Remaining: " + std::to_string(selUnit->buildsLeft) + " / " + std::to_string(maxB);
                DrawText(binfo.c_str(), static_cast<int>(sx + 16), static_cast<int>(sy), 13, GOLD);
                sy += 18.0f;
            }
            size_t suIdx = static_cast<size_t>(selUnit->y * view.width + selUnit->x);
            if (view.resources[suIdx] != ResourceType::None && !view.developed[suIdx]) {
                bool inBorders = (view.tileOwners[suIdx] == view.myId);
                bool isBuilder = (selUnit->type == UnitType::Builder);
                ResourceType res = view.resources[suIdx];
                bool techUnlocked = (res == ResourceType::Wood)
                    ? hasTechInMask(myTechMask, TechId::Woodworking)
                    : hasTechInMask(myTechMask, TechId::Mining);
                std::string devLbl = !inBorders ? "Outside City Borders"
                    : (!isBuilder ? "Builder Required to Harvest"
                                  : (!techUnlocked ? (res == ResourceType::Wood ? "Requires Woodworking" : "Requires Mining")
                                                   : "Build Harvester (E)"));
                if (drawButton(Rectangle{sx + 16, sy, sidebarW - 32, 32}, devLbl.c_str(),
                               Color{140, 95, 35, 255}, Color{175, 120, 48, 255}, audio,
                               inBorders && isBuilder && techUnlocked && isMyTurn && selUnit->movesLeft > 0 && selUnit->buildsLeft > 0)) {
                    PacketWriter w(MsgType::DevelopTile);
                    w.writeU32(selUnit->id);
                    conn.queuePacket(w.finalize());
                }
                sy += 38.0f;
            }
            if (selUnit->type == UnitType::Constructor) {
                bool inBorders = (view.tileOwners[suIdx] == view.myId);
                bool onCity = false;
                for (const auto& c : view.cities) {
                    if (c.x == selUnit->x && c.y == selUnit->y) { onCity = true; break; }
                }
                bool slotFree = (view.buildings[suIdx] == BuildingType::None);
                bool canBuildHere = inBorders && !onCity && slotFree && isMyTurn && selUnit->movesLeft > 0 && selUnit->buildsLeft > 0;
                std::string libLbl = !inBorders ? "Outside City Borders"
                    : (onCity ? "Cannot Build on City"
                              : (!slotFree ? "Tile Already Has Building" : "Build Library +2 Sci/t (E)"));
                if (drawButton(Rectangle{sx + 16, sy, sidebarW - 32, 30}, libLbl.c_str(),
                               Color{42, 95, 138, 255}, Color{58, 125, 180, 255}, audio, canBuildHere)) {
                    PacketWriter w(MsgType::ConstructBuilding);
                    w.writeU32(selUnit->id);
                    w.writeU8(static_cast<uint8_t>(BuildingType::Library));
                    conn.queuePacket(w.finalize());
                }
                sy += 34.0f;
                bool hasSchol = hasTechInMask(myTechMask, TechId::Scholarship);
                std::string acaLbl = hasSchol ? "Build Academy +4 Sci/t (R)" : "Academy (Req: Scholarship)";
                if (drawButton(Rectangle{sx + 16, sy, sidebarW - 32, 30}, acaLbl.c_str(),
                               Color{70, 72, 145, 255}, Color{95, 98, 185, 255}, audio, canBuildHere && hasSchol)) {
                    PacketWriter w(MsgType::ConstructBuilding);
                    w.writeU32(selUnit->id);
                    w.writeU8(static_cast<uint8_t>(BuildingType::Academy));
                    conn.queuePacket(w.finalize());
                }
                sy += 36.0f;
            }
            if (selUnit->type == UnitType::Settler) {
                if (drawButton(Rectangle{sx + 16, sy, sidebarW - 32, 34}, "Found City (F)", Color{46, 115, 78, 255}, Color{58, 145, 98, 255}, audio, isMyTurn)) {
                    PacketWriter w(MsgType::FoundCity);
                    w.writeU32(selUnit->id);
                    w.writeString(name + "_City_" + std::to_string(cityCounter++));
                    conn.queuePacket(w.finalize());
                }
                sy += 42.0f;
            }
        } else if (selCity) {
            std::string ctitle = selCity->name + " (Pop " + std::to_string(selCity->pop) + " | HP " + std::to_string(selCity->hp) + "/" + std::to_string(CITY_MAX_HP) + ")";
            DrawText(ctitle.c_str(), static_cast<int>(sx + 16), static_cast<int>(sy), 15, RAYWHITE);
            sy += 20.0f;
            std::string cprod = std::string("Producing: ") + productionName(selCity->producing);
            DrawText(cprod.c_str(), static_cast<int>(sx + 16), static_cast<int>(sy), 14, GOLD);
            sy += 20.0f;

            // Production Progress Bar + Missing-Resource Warning
            ProductionCostSpec curSpec = productionSpec(selCity->producing, myBuildersBuilt);
            int32_t cost = curSpec.prod;
            int32_t prodRate = 3 + selCity->pop * 2;
            std::string missingRes;
            if (myGold < curSpec.gold) missingRes += std::to_string(curSpec.gold - myGold) + "G";
            if (myWood < curSpec.wood) {
                if (!missingRes.empty()) missingRes += ", ";
                missingRes += std::to_string(curSpec.wood - myWood) + "W";
            }
            if (myIron < curSpec.iron) {
                if (!missingRes.empty()) missingRes += ", ";
                missingRes += std::to_string(curSpec.iron - myIron) + "Fe";
            }
            bool stalledOnRes = (selCity->productionStored >= cost && !missingRes.empty());
            std::string barText = stalledOnRes
                ? ("STALLED - Need " + missingRes)
                : (std::to_string(selCity->productionStored) + " / " + std::to_string(cost) +
                   "  (+" + std::to_string(prodRate) + "/turn)");
            Color barCol = stalledOnRes ? Color{195, 68, 58, 255} : Color{215, 135, 45, 255};
            drawProgressBar(Rectangle{sx + 16, sy, sidebarW - 32, 22},
                            selCity->productionStored, cost, barCol, barText);
            sy += 26.0f;
            if (!missingRes.empty()) {
                std::string warn = (stalledOnRes ? "Waiting on resources: " : "Will need: ") + missingRes;
                DrawText(warn.c_str(), static_cast<int>(sx + 16), static_cast<int>(sy), 13,
                         stalledOnRes ? Color{245, 110, 95, 255} : Color{245, 195, 95, 255});
                sy += 18.0f;
            } else {
                sy += 2.0f;
            }

            const ProductionType meleeOpt = hasTechInMask(myTechMask, TechId::Swordsmanship)
                ? ProductionType::Swordsman : ProductionType::Warrior;
            const ProductionType rangedOpt = hasTechInMask(myTechMask, TechId::Fletching)
                ? ProductionType::Crossbowman : ProductionType::Archer;
            const ProductionType guardOpt = hasTechInMask(myTechMask, TechId::BastionCraft)
                ? ProductionType::Knight : ProductionType::Defender;
            const ProductionType opts[7] = {
                ProductionType::Builder,
                ProductionType::Constructor,
                meleeOpt,
                rangedOpt,
                guardOpt,
                ProductionType::Settler,
                ProductionType::Monument
            };
            ProductionType hoveredProd = ProductionType::None;
            float hoveredY = 0.0f;
            for (ProductionType pt : opts) {
                Rectangle btnRect{sx + 16, sy, sidebarW - 32, 26};
                if (CheckCollisionPointRec(GetMousePosition(), btnRect)) {
                    hoveredProd = pt;
                    hoveredY = sy;
                }
                std::string lbl = productionButtonLabel(pt, myBuildersBuilt);
                if (drawButton(btnRect, lbl.c_str(),
                               Color{52, 60, 76, 255}, Color{72, 84, 106, 255}, audio, isMyTurn)) {
                    PacketWriter w(MsgType::SetProduction);
                    w.writeU32(selCity->id);
                    w.writeU8(static_cast<uint8_t>(pt));
                    conn.queuePacket(w.finalize());
                }
                sy += 30.0f;
            }
            if (hoveredProd != ProductionType::None) {
                ProductionInfo info = getProductionInfo(hoveredProd, myBuildersBuilt);
                float tipW = 340.0f;
                float tipH = 104.0f;
                float tipX = sx - tipW - 12.0f;
                float tipY = std::clamp(hoveredY - 12.0f, topBarH + 10.0f, static_cast<float>(screenH) - tipH - 12.0f);
                Rectangle tipRect{tipX, tipY, tipW, tipH};
                DrawRectangleRounded(tipRect, 0.08f, 6, Color{18, 22, 30, 242});
                DrawRectangleRoundedLinesEx(tipRect, 0.08f, 6, 1.5f, GOLD);
                DrawText(info.title.c_str(), static_cast<int>(tipX + 12), static_cast<int>(tipY + 10), 16, GOLD);
                DrawText(info.stats.c_str(), static_cast<int>(tipX + 12), static_cast<int>(tipY + 32), 13, SKYBLUE);
                DrawText(info.desc1.c_str(), static_cast<int>(tipX + 12), static_cast<int>(tipY + 54), 13, RAYWHITE);
                DrawText(info.desc2.c_str(), static_cast<int>(tipX + 12), static_cast<int>(tipY + 72), 13, LIGHTGRAY);
            }
        } else {
            DrawText("Click a unit or city on map.", static_cast<int>(sx + 16), static_cast<int>(sy), 14, GRAY);
            sy += 20.0f;
            DrawText("WASD / Right-Drag: Pan | Wheel: Zoom", static_cast<int>(sx + 16), static_cast<int>(sy), 13, GRAY);
            sy += 22.0f;
        }

        if (hoverX >= 0 && hasSnapshot) {
            size_t hIdx = static_cast<size_t>(hoverY * view.width + hoverX);
            if (view.fog[hIdx] != VisibilityState::Unexplored) {
                TerrainType ht = view.terrain[hIdx];
                int32_t mc = terrainMoveCost(ht);
                std::string resStr;
                if (view.resources[hIdx] != ResourceType::None) {
                    resStr = std::string(" [") + resourceName(view.resources[hIdx]) +
                             (view.developed[hIdx] ? " - Dev" : "") + "]";
                }
                std::string bldStr;
                if (view.buildings[hIdx] != BuildingType::None) {
                    bldStr = std::string(" {") + buildingName(view.buildings[hIdx]) + "}";
                }
                std::string tInfo = std::string("Tile (") + std::to_string(hoverX) + "," + std::to_string(hoverY) + "): " +
                                    terrainName(ht) + resStr + bldStr + " | " + (mc > 0 ? (std::to_string(mc) + " MP") : "Impassable");
                DrawText(tInfo.c_str(), static_cast<int>(sx + 16), static_cast<int>(sy), 13, Color{180, 210, 240, 255});
                sy += 20.0f;
            }
        }

        // Scoreboard
        sy = std::max(sy + 8.0f, 415.0f);
        DrawText("Players", static_cast<int>(sx + 16), static_cast<int>(sy), 18, SKYBLUE);
        sy += 24.0f;
        for (const auto& p : view.players) {
            DrawCircle(static_cast<int>(sx + 24), static_cast<int>(sy + 8), 6.0f, playerColor(p.id));
            std::string pline = p.name + " : " + std::to_string(p.score) + (p.alive ? "" : " [ELIMINATED]");
            DrawText(pline.c_str(), static_cast<int>(sx + 38), static_cast<int>(sy), 15, p.alive ? RAYWHITE : GRAY);
            sy += 22.0f;
        }

        // Event Feed
        sy += 10.0f;
        DrawText("Event Log", static_cast<int>(sx + 16), static_cast<int>(sy), 18, SKYBLUE);
        sy += 22.0f;
        for (size_t i = 0; i < eventFeed.size() && sy < screenH - 72; ++i) {
            DrawText(eventFeed[i].c_str(), static_cast<int>(sx + 16), static_cast<int>(sy), 13, LIGHTGRAY);
            sy += 18.0f;
        }

        // End Turn Button
        if (drawButton(Rectangle{sx + 16, static_cast<float>(screenH) - 56.0f, sidebarW - 32, 40},
                       isMyTurn ? "End Turn (Space)" : "Waiting...",
                       Color{41, 98, 178, 255}, Color{56, 125, 224, 255}, audio, isMyTurn)) {
            PacketWriter w(MsgType::EndTurn);
            conn.queuePacket(w.finalize());
        }

        // Turn-transition Chyron banner
        if (screen == ScreenState::Playing && chyronTimer > 0.0f) {
            chyronTimer = std::max(0.0f, chyronTimer - dt);
            float alpha = 1.0f;
            if (chyronTimer > 2.2f) alpha = (2.6f - chyronTimer) / 0.4f;
            else if (chyronTimer < 0.6f) alpha = chyronTimer / 0.6f;
            alpha = std::clamp(alpha, 0.0f, 1.0f);

            float chW = std::min(460.0f, mapArea.width - 40.0f);
            float chH = 68.0f;
            float chX = (mapArea.width - chW) * 0.5f;
            float chY = topBarH + 16.0f;
            Rectangle chRect{chX, chY, chW, chH};
            DrawRectangleRounded(chRect, 0.16f, 8, Fade(Color{16, 20, 28, 255}, 0.88f * alpha));
            DrawRectangleRoundedLinesEx(chRect, 0.16f, 8, 2.0f, Fade(GOLD, alpha));

            int tw = MeasureText(chyronTitle.c_str(), 24);
            int sw = MeasureText(chyronSub.c_str(), 14);
            DrawText(chyronTitle.c_str(), static_cast<int>(chX + (chW - tw) * 0.5f), static_cast<int>(chY + 10), 24, Fade(GOLD, alpha));
            DrawText(chyronSub.c_str(), static_cast<int>(chX + (chW - sw) * 0.5f), static_cast<int>(chY + 40), 14, Fade(RAYWHITE, alpha));
        }

        // =========================================================
        // TECH TREE MODAL OVERLAY
        // =========================================================
        if (screen == ScreenState::Playing && showTechTree) {
            DrawRectangle(0, 0, screenW, screenH, Color{8, 11, 16, 185});
            float mw = 840.0f;
            float mh = 510.0f;
            float mx = (screenW - mw) * 0.5f;
            float my = (screenH - mh) * 0.5f;
            Rectangle modal{mx, my, mw, mh};
            DrawRectangleRounded(modal, 0.04f, 8, Color{22, 27, 36, 250});
            DrawRectangleRoundedLinesEx(modal, 0.04f, 8, 2.0f, SKYBLUE);

            DrawText("TECHNOLOGY TREE", static_cast<int>(mx + 26), static_cast<int>(my + 20), 24, GOLD);
            std::string sciSummary = "Science Output: +" + std::to_string(mySciPerTurn) + " / turn   |   Total Science: " + std::to_string(myScience);
            DrawText(sciSummary.c_str(), static_cast<int>(mx + 26), static_cast<int>(my + 50), 15, SKYBLUE);

            if (drawButton(Rectangle{mx + mw - 126.0f, my + 18.0f, 104.0f, 34.0f}, "Close [T]",
                           Color{110, 48, 56, 255}, Color{145, 65, 76, 255}, audio)) {
                showTechTree = false;
            }

            DrawText("TIER 1", static_cast<int>(mx + 115), static_cast<int>(my + 84), 14, GRAY);
            DrawText("TIER 2", static_cast<int>(mx + 385), static_cast<int>(my + 84), 14, GRAY);
            DrawText("TIER 3", static_cast<int>(mx + 655), static_cast<int>(my + 84), 14, GRAY);

            struct TechNodeLayout {
                TechId id;
                Rectangle rect;
            };
            TechNodeLayout nodes[6] = {
                {TechId::Woodworking,   {mx + 34,  my + 125, 232, 112}},
                {TechId::Mining,        {mx + 34,  my + 295, 232, 112}},
                {TechId::Fletching,     {mx + 304, my + 106, 232, 105}},
                {TechId::Scholarship,   {mx + 304, my + 224, 232, 105}},
                {TechId::Swordsmanship, {mx + 304, my + 342, 232, 105}},
                {TechId::BastionCraft,  {mx + 574, my + 342, 232, 105}}
            };

            auto nodeRectFor = [&](TechId id) -> Rectangle {
                for (const auto& n : nodes) if (n.id == id) return n.rect;
                return Rectangle{};
            };

            // Draw prerequisite connector lines
            for (const auto& n : nodes) {
                TechId pre = techPrereq(n.id);
                if (pre != TechId::None) {
                    Rectangle pr = nodeRectFor(pre);
                    Vector2 p1{pr.x + pr.width, pr.y + pr.height * 0.5f};
                    Vector2 p2{n.rect.x, n.rect.y + n.rect.height * 0.5f};
                    bool preDone = hasTechInMask(myTechMask, pre);
                    DrawLineEx(p1, p2, 2.5f, preDone ? Color{95, 195, 130, 255} : Color{75, 85, 102, 255});
                }
            }

            Vector2 mpos = GetMousePosition();
            for (const auto& n : nodes) {
                bool done = hasTechInMask(myTechMask, n.id);
                bool active = (myActiveTech == n.id);
                bool avail = canResearchTech(myTechMask, n.id);
                bool hovered = avail && CheckCollisionPointRec(mpos, n.rect);

                Color cardBg = done ? Color{30, 74, 52, 255}
                    : (active ? Color{78, 66, 32, 255}
                              : (avail ? (hovered ? Color{48, 76, 118, 255} : Color{34, 48, 72, 255})
                                       : Color{28, 32, 40, 255}));
                Color borderCol = done ? Color{95, 220, 135, 255}
                    : (active ? GOLD : (avail ? SKYBLUE : Color{65, 72, 86, 255}));

                DrawRectangleRounded(n.rect, 0.10f, 6, cardBg);
                DrawRectangleRoundedLinesEx(n.rect, 0.10f, 6, (active || hovered) ? 2.2f : 1.4f, borderCol);

                std::string hdr = std::string(techName(n.id)) + " (" + std::to_string(techCost(n.id)) + " Sci)";
                DrawText(hdr.c_str(), static_cast<int>(n.rect.x + 10), static_cast<int>(n.rect.y + 10), 15,
                         done ? Color{140, 245, 165, 255} : (active ? GOLD : RAYWHITE));

                const char* statusStr = done ? "RESEARCHED"
                    : (active ? "RESEARCHING" : (avail ? "Click to Research" : "Locked"));
                Color statusCol = done ? Color{125, 235, 150, 255}
                    : (active ? GOLD : (avail ? SKYBLUE : GRAY));
                DrawText(statusStr, static_cast<int>(n.rect.x + 10), static_cast<int>(n.rect.y + 32), 13, statusCol);

                if (active) {
                    std::string ptxt = std::to_string(myActiveTechProg) + " / " + std::to_string(techCost(n.id));
                    drawProgressBar(Rectangle{n.rect.x + 10, n.rect.y + 50, n.rect.width - 20, 16},
                                    myActiveTechProg, techCost(n.id), Color{220, 165, 45, 255}, ptxt);
                }

                DrawText(techUnlockDesc(n.id), static_cast<int>(n.rect.x + 10),
                         static_cast<int>(n.rect.y + (active ? 74 : 58)), 12, LIGHTGRAY);

                if (hovered && IsMouseButtonPressed(MOUSE_BUTTON_LEFT)) {
                    PacketWriter w(MsgType::SelectTech);
                    w.writeU8(static_cast<uint8_t>(n.id));
                    conn.queuePacket(w.finalize());
                    audio.playClick();
                }
            }
        }

        // =========================================================
        // SCREEN 4: GAME WIN / DEFEAT SCREEN
        // =========================================================
        if (screen == ScreenState::GameOver) {
            DrawRectangle(0, 0, screenW, screenH, Color{8, 11, 16, 210});

            float panelW = 580.0f;
            float panelH = 440.0f;
            float px = (screenW - panelW) * 0.5f;
            float py = (screenH - panelH) * 0.5f;
            Rectangle panel{px, py, panelW, panelH};

            const bool iWon = (view.winnerId == view.myId);
            DrawRectangleRounded(panel, 0.04f, 8, Color{24, 29, 39, 255});
            DrawRectangleRoundedLinesEx(panel, 0.04f, 8, 2.5f, iWon ? GOLD : Color{210, 75, 85, 255});

            const char* headline = iWon ? "VICTORY!" : "DEFEAT";
            int hw = MeasureText(headline, 44);
            DrawText(headline, static_cast<int>(px + (panelW - hw) * 0.5f), static_cast<int>(py + 28), 44,
                     iWon ? GOLD : Color{235, 85, 95, 255});

            std::string winnerName = "Player " + std::to_string(view.winnerId);
            for (const auto& p : view.players) {
                if (p.id == view.winnerId) winnerName = p.name;
            }
            std::string sub = "Winner: " + winnerName +
                              (view.gameOverReason.empty() ? "" : ("  (" + view.gameOverReason + ")"));
            int subW = MeasureText(sub.c_str(), 18);
            DrawText(sub.c_str(), static_cast<int>(px + (panelW - subW) * 0.5f), static_cast<int>(py + 82), 18, RAYWHITE);

            std::vector<GuiPlayer> ranked = view.players;
            std::sort(ranked.begin(), ranked.end(), [](const GuiPlayer& a, const GuiPlayer& b) {
                return a.score > b.score;
            });

            float ry = py + 128.0f;
            DrawText("Final Standings", static_cast<int>(px + 40), static_cast<int>(ry), 18, SKYBLUE);
            ry += 28.0f;
            for (size_t i = 0; i < ranked.size() && i < 6; ++i) {
                const auto& p = ranked[i];
                DrawCircle(static_cast<int>(px + 48), static_cast<int>(ry + 9), 6.0f, playerColor(p.id));
                std::ostringstream row;
                row << (i + 1) << ". " << p.name << (p.isBot ? " [BOT]" : "")
                    << "  -  Score: " << p.score << (p.alive ? "" : " (Eliminated)");
                DrawText(row.str().c_str(), static_cast<int>(px + 64), static_cast<int>(ry), 16,
                         p.id == view.winnerId ? GOLD : RAYWHITE);
                ry += 26.0f;
            }

            int myCities = 0, myUnits = 0;
            for (const auto& c : view.cities) if (c.ownerId == view.myId) ++myCities;
            for (const auto& u : view.units) if (u.ownerId == view.myId) ++myUnits;
            std::ostringstream emp;
            emp << "Your Empire: Turns " << view.turn << "  |  Cities " << myCities
                << "  |  Units " << myUnits << "  |  Sci " << myScience << "  |  Cul " << myCulture;
            DrawText(emp.str().c_str(), static_cast<int>(px + 40), static_cast<int>(py + 318), 15, LIGHTGRAY);

            if (drawButton(Rectangle{px + 40, py + 362, 240, 44}, "Return to Title",
                           Color{41, 98, 178, 255}, Color{56, 125, 224, 255}, audio)) {
                conn.close();
                screen = ScreenState::Intro;
            }
            if (drawButton(Rectangle{px + panelW - 280, py + 362, 240, 44}, "Quit Game",
                           Color{120, 52, 58, 255}, Color{155, 68, 76, 255}, audio)) {
                break;
            }
        }

        EndDrawing();
    }

    audio.shutdown();
    CloseWindow();
    return 0;
}