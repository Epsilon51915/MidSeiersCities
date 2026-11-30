#include "net_socket.hpp"
#include "protocol.hpp"

#include <raylib.h>

#include <algorithm>
#include <csignal>
#include <cstdint>
#include <iostream>
#include <poll.h>
#include <sstream>
#include <string>
#include <vector>

using namespace civnet;

namespace {

struct GuiUnit {
    uint32_t id = 0;
    uint32_t ownerId = 0;
    UnitType type = UnitType::Warrior;
    int32_t x = 0;
    int32_t y = 0;
    int32_t hp = 100;
    int32_t movesLeft = 0;
};

struct GuiCity {
    uint32_t id = 0;
    uint32_t ownerId = 0;
    std::string name;
    int32_t x = 0;
    int32_t y = 0;
    int32_t pop = 1;
    ProductionType producing = ProductionType::Warrior;
};

struct GuiPlayer {
    uint32_t id = 0;
    std::string name;
    bool isBot = false;
    bool alive = true;
    bool endedTurn = false;
    int32_t score = 0;
    int32_t science = 0;
    int32_t culture = 0;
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
    std::vector<GuiPlayer> players;
    std::vector<GuiUnit> units;
    std::vector<GuiCity> cities;
};

void parseSnapshot(PacketReader& r, GuiView& view) {
    view.turn = r.readI32();
    view.activePlayerId = r.readU32();
    view.turnMode = r.readU8();
    view.gameOver = r.readBool();
    view.winnerId = r.readU32();
    view.width = r.readI32();
    view.height = r.readI32();

    size_t nTiles = static_cast<size_t>(view.width * view.height);
    view.fog.resize(nTiles);
    view.terrain.resize(nTiles);
    for (size_t i = 0; i < nTiles; ++i) {
        view.fog[i] = static_cast<VisibilityState>(r.readU8());
        view.terrain[i] = static_cast<TerrainType>(r.readU8());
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
        view.players[i].science = r.readI32();
        view.players[i].culture = r.readI32();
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
        case TerrainType::Grass:  return Color{102, 173, 94, 255};
        case TerrainType::Plains: return Color{186, 178, 102, 255};
        case TerrainType::Forest: return Color{54, 117, 64, 255};
        case TerrainType::Hills:  return Color{138, 126, 107, 255};
        case TerrainType::Water:  return Color{47, 107, 168, 255};
        default: return DARKGRAY;
    }
}

const char* productionLabel(ProductionType p) {
    switch (p) {
        case ProductionType::Warrior:  return "Warrior (15)";
        case ProductionType::Settler:  return "Settler (25)";
        case ProductionType::Monument: return "Monument (20)";
        default: return "None";
    }
}

bool drawButton(Rectangle rect, const char* label, Color bg, Color hoverBg, bool enabled = true) {
    Vector2 mouse = GetMousePosition();
    bool hovered = enabled && CheckCollisionPointRec(mouse, rect);
    Color c = !enabled ? Color{60, 64, 72, 255} : (hovered ? hoverBg : bg);
    DrawRectangleRounded(rect, 0.2f, 6, c);
    DrawRectangleRoundedLinesEx(rect, 0.2f, 6, 1.5f, enabled ? Color{140, 150, 168, 255} : Color{80, 84, 92, 255});
    int fontSize = 16;
    int tw = MeasureText(label, fontSize);
    DrawText(label,
             static_cast<int>(rect.x + (rect.width - tw) * 0.5f),
             static_cast<int>(rect.y + (rect.height - fontSize) * 0.5f),
             fontSize,
             enabled ? RAYWHITE : GRAY);
    return hovered && IsMouseButtonPressed(MOUSE_BUTTON_LEFT);
}

} // namespace

int main(int argc, char* argv[]) {
    std::signal(SIGPIPE, SIG_IGN);

    std::string host = "127.0.0.1";
    uint16_t port = 7777;
    std::string name = "Player1";
    uint32_t token = 0;

    for (int i = 1; i < argc; ++i) {
        std::string arg = argv[i];
        if (arg == "--host" && i + 1 < argc) host = argv[++i];
        else if (arg == "--port" && i + 1 < argc) port = static_cast<uint16_t>(std::stoi(argv[++i]));
        else if (arg == "--name" && i + 1 < argc) name = argv[++i];
        else if (arg == "--token" && i + 1 < argc) token = static_cast<uint32_t>(std::stoul(argv[++i]));
    }

    TcpConnection conn;
    std::string err;
    if (!TcpConnection::connectTo(host, port, conn, err)) {
        std::cerr << "Failed to connect to " << host << ":" << port << " -> " << err << "\n";
        return 1;
    }

    PacketWriter joinW(MsgType::JoinRequest);
    joinW.writeU32(PROTOCOL_VERSION);
    joinW.writeString(name);
    joinW.writeU32(token);
    if (!conn.sendBlocking(joinW.finalize())) {
        std::cerr << "Failed to send JoinRequest\n";
        return 1;
    }

    SetConfigFlags(FLAG_WINDOW_RESIZABLE | FLAG_MSAA_4X_HINT);
    InitWindow(1280, 800, ("CivNet - " + name).c_str());
    SetTargetFPS(60);

    GuiView view;
    bool joined = false;
    bool hasSnapshot = false;
    uint32_t selectedUnitId = 0;
    uint32_t selectedCityId = 0;
    int cityCounter = 1;

    std::vector<std::string> eventFeed;
    auto pushFeed = [&](const std::string& msg) {
        eventFeed.push_back(msg);
        if (eventFeed.size() > 14) eventFeed.erase(eventFeed.begin());
    };
    pushFeed("Connecting to " + host + ":" + std::to_string(port) + "...");

    constexpr float TILE_SIZE = 64.0f;
    Camera2D cam{};
    cam.target = Vector2{view.width * TILE_SIZE * 0.5f, view.height * TILE_SIZE * 0.5f};
    cam.offset = Vector2{460.0f, 400.0f};
    cam.zoom = 1.0f;

    while (!WindowShouldClose()) {
        // 1. Poll network non-blockingly each frame
        struct pollfd pfd{conn.fd(), static_cast<short>(POLLIN | (conn.hasPendingWrites() ? POLLOUT : 0)), 0};
        if (conn.isOpen() && ::poll(&pfd, 1, 0) > 0) {
            if (pfd.revents & POLLIN) {
                std::vector<std::vector<uint8_t>> payloads;
                if (!conn.readIncoming(payloads)) {
                    pushFeed("Disconnected from server.");
                    conn.close();
                } else {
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
                            pushFeed("Joined as Player " + std::to_string(view.myId) + " (token=" + std::to_string(view.myToken) + ")");
                        } else if (type == MsgType::GameSnapshot) {
                            parseSnapshot(r, view);
                            hasSnapshot = true;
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
                            pushFeed("GAME OVER: Winner ID " + std::to_string(view.winnerId) + " (" + view.gameOverReason + ")");
                        }
                    }
                }
            }
            if (conn.isOpen() && conn.hasPendingWrites()) {
                conn.flushWrites();
            }
        }

        const int screenW = GetScreenWidth();
        const int screenH = GetScreenHeight();
        const float topBarH = 52.0f;
        const float sidebarW = 320.0f;
        Rectangle mapArea{0.0f, topBarH, static_cast<float>(screenW) - sidebarW, static_cast<float>(screenH) - topBarH};
        cam.offset = Vector2{mapArea.width * 0.5f, topBarH + mapArea.height * 0.5f};

        // 2. Camera pan & zoom
        float panSpeed = 420.0f * GetFrameTime() / cam.zoom;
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
            cam.zoom = std::clamp(cam.zoom + wheel * 0.12f, 0.45f, 2.2f);
        }

        const bool isMyTurn = joined && hasSnapshot && !view.gameOver &&
                              (view.turnMode == 1 || view.activePlayerId == view.myId);

        // Find currently selected unit/city pointers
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

        // 3. Map click interactions
        if (hasSnapshot && IsMouseButtonPressed(MOUSE_BUTTON_LEFT) && CheckCollisionPointRec(GetMousePosition(), mapArea)) {
            Vector2 worldPos = GetScreenToWorld2D(GetMousePosition(), cam);
            int32_t tx = static_cast<int32_t>(worldPos.x / TILE_SIZE);
            int32_t ty = static_cast<int32_t>(worldPos.y / TILE_SIZE);

            if (tx >= 0 && tx < view.width && ty >= 0 && ty < view.height && worldPos.x >= 0 && worldPos.y >= 0) {
                // Check if clicking an adjacent tile with an active friendly unit selected
                bool issuedOrder = false;
                if (isMyTurn && selUnit && selUnit->ownerId == view.myId && selUnit->movesLeft > 0) {
                    int32_t dist = std::max(std::abs(selUnit->x - tx), std::abs(selUnit->y - ty));
                    if (dist == 1) {
                        const GuiUnit* targetEnemy = nullptr;
                        const GuiUnit* targetFriend = nullptr;
                        for (const auto& u : view.units) {
                            if (u.x == tx && u.y == ty) {
                                if (u.ownerId == view.myId) targetFriend = &u;
                                else targetEnemy = &u;
                            }
                        }
                        if (targetEnemy && selUnit->type == UnitType::Warrior) {
                            PacketWriter w(MsgType::AttackUnit);
                            w.writeU32(selUnit->id);
                            w.writeI32(tx);
                            w.writeI32(ty);
                            conn.queuePacket(w.finalize());
                            issuedOrder = true;
                        } else if (!targetEnemy && !targetFriend &&
                                   view.terrain[static_cast<size_t>(ty * view.width + tx)] != TerrainType::Water) {
                            PacketWriter w(MsgType::MoveUnit);
                            w.writeU32(selUnit->id);
                            w.writeI32(tx);
                            w.writeI32(ty);
                            conn.queuePacket(w.finalize());
                            issuedOrder = true;
                        }
                    }
                }

                if (!issuedOrder) {
                    selectedUnitId = 0;
                    selectedCityId = 0;
                    for (const auto& u : view.units) {
                        if (u.x == tx && u.y == ty && u.ownerId == view.myId) {
                            selectedUnitId = u.id;
                            break;
                        }
                    }
                    if (selectedUnitId == 0) {
                        for (const auto& c : view.cities) {
                            if (c.x == tx && c.y == ty && c.ownerId == view.myId) {
                                selectedCityId = c.id;
                                break;
                            }
                        }
                    }
                }
            }
        }

        // Keyboard shortcuts
        if (isMyTurn && selUnit && selUnit->ownerId == view.myId && selUnit->type == UnitType::Settler && IsKeyPressed(KEY_F)) {
            PacketWriter w(MsgType::FoundCity);
            w.writeU32(selUnit->id);
            w.writeString(name + "_City_" + std::to_string(cityCounter++));
            conn.queuePacket(w.finalize());
        }
        if (isMyTurn && IsKeyPressed(KEY_SPACE)) {
            PacketWriter w(MsgType::EndTurn);
            conn.queuePacket(w.finalize());
        }

        // 4. Render frame
        BeginDrawing();
        ClearBackground(Color{18, 22, 28, 255});

        // Map viewport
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

                    // Terrain glyph
                    if (view.terrain[idx] == TerrainType::Hills) {
                        DrawTriangle(
                            Vector2{tileRect.x + 18, tileRect.y + 44},
                            Vector2{tileRect.x + 46, tileRect.y + 44},
                            Vector2{tileRect.x + 32, tileRect.y + 20},
                            Fade(DARKBROWN, 0.55f));
                    } else if (view.terrain[idx] == TerrainType::Forest) {
                        DrawCircle(static_cast<int>(tileRect.x + 24), static_cast<int>(tileRect.y + 34), 9.0f, Fade(DARKGREEN, 0.7f));
                        DrawCircle(static_cast<int>(tileRect.x + 40), static_cast<int>(tileRect.y + 30), 8.0f, Fade(DARKGREEN, 0.7f));
                    }
                }
            }

            // Highlight reachable adjacent tiles for selected unit
            if (isMyTurn && selUnit && selUnit->ownerId == view.myId && selUnit->movesLeft > 0) {
                for (int32_t dy = -1; dy <= 1; ++dy) {
                    for (int32_t dx = -1; dx <= 1; ++dx) {
                        if (dx == 0 && dy == 0) continue;
                        int32_t nx = selUnit->x + dx;
                        int32_t ny = selUnit->y + dy;
                        if (nx < 0 || nx >= view.width || ny < 0 || ny >= view.height) continue;
                        if (view.terrain[static_cast<size_t>(ny * view.width + nx)] == TerrainType::Water) continue;
                        Rectangle r{nx * TILE_SIZE + 2, ny * TILE_SIZE + 2, TILE_SIZE - 4, TILE_SIZE - 4};
                        DrawRectangleLinesEx(r, 2.5f, Fade(GOLD, 0.85f));
                    }
                }
            }

            // Draw cities
            for (const auto& c : view.cities) {
                float cx = c.x * TILE_SIZE + TILE_SIZE * 0.5f;
                float cy = c.y * TILE_SIZE + TILE_SIZE * 0.5f;
                Color pc = playerColor(c.ownerId);
                DrawRectangle(static_cast<int>(cx - 18), static_cast<int>(cy - 18), 36, 36, pc);
                DrawRectangleLinesEx(Rectangle{cx - 18, cy - 18, 36, 36}, 2.0f, RAYWHITE);
                DrawText(std::to_string(c.pop).c_str(), static_cast<int>(cx - 4), static_cast<int>(cy - 8), 16, RAYWHITE);
                int nw = MeasureText(c.name.c_str(), 14);
                DrawRectangle(static_cast<int>(cx - nw * 0.5f - 4), static_cast<int>(cy + 20), nw + 8, 18, Color{15, 18, 24, 210});
                DrawText(c.name.c_str(), static_cast<int>(cx - nw * 0.5f), static_cast<int>(cy + 22), 14, RAYWHITE);
            }

            // Draw units
            for (const auto& u : view.units) {
                float ux = u.x * TILE_SIZE + TILE_SIZE * 0.5f;
                float uy = u.y * TILE_SIZE + TILE_SIZE * 0.5f;
                Color pc = playerColor(u.ownerId);
                DrawCircle(static_cast<int>(ux), static_cast<int>(uy), 16.0f, pc);
                if (u.id == selectedUnitId) {
                    DrawCircleLines(static_cast<int>(ux), static_cast<int>(uy), 21.0f, GOLD);
                } else {
                    DrawCircleLines(static_cast<int>(ux), static_cast<int>(uy), 16.0f, RAYWHITE);
                }
                const char* glyph = (u.type == UnitType::Settler) ? "S" : "W";
                DrawText(glyph, static_cast<int>(ux - 5), static_cast<int>(uy - 8), 16, RAYWHITE);

                // HP bar
                float hpRatio = std::clamp(u.hp / 100.0f, 0.0f, 1.0f);
                DrawRectangle(static_cast<int>(ux - 16), static_cast<int>(uy - 24), 32, 4, BLACK);
                DrawRectangle(static_cast<int>(ux - 16), static_cast<int>(uy - 24), static_cast<int>(32 * hpRatio), 4, GREEN);
            }
        }

        EndMode2D();
        EndScissorMode();

        // Top HUD Bar
        DrawRectangle(0, 0, screenW, static_cast<int>(topBarH), Color{28, 33, 43, 255});
        DrawLine(0, static_cast<int>(topBarH), screenW, static_cast<int>(topBarH), Color{58, 66, 82, 255});

        if (!hasSnapshot) {
            DrawText("Waiting for lobby to fill & game to start...", 20, 16, 18, LIGHTGRAY);
        } else {
            int32_t myScience = 0, myCulture = 0, myScore = 0;
            for (const auto& p : view.players) {
                if (p.id == view.myId) {
                    myScience = p.science;
                    myCulture = p.culture;
                    myScore = p.score;
                }
            }
            std::ostringstream hud;
            hud << "Turn " << view.turn
                << "  |  Score: " << myScore
                << "  |  Science: " << myScience
                << "  |  Culture: " << myCulture
                << "  |  " << (isMyTurn ? "YOUR TURN" : "Waiting for other player...");
            DrawText(hud.str().c_str(), 18, 16, 18, isMyTurn ? Color{120, 230, 140, 255} : LIGHTGRAY);
        }

        // Right Sidebar
        float sx = static_cast<float>(screenW) - sidebarW;
        DrawRectangle(static_cast<int>(sx), static_cast<int>(topBarH), static_cast<int>(sidebarW), screenH - static_cast<int>(topBarH), Color{24, 28, 36, 255});
        DrawLine(static_cast<int>(sx), static_cast<int>(topBarH), static_cast<int>(sx), screenH, Color{58, 66, 82, 255});

        float sy = topBarH + 16.0f;
        DrawText("Selection", static_cast<int>(sx + 16), static_cast<int>(sy), 18, SKYBLUE);
        sy += 26.0f;

        if (selUnit) {
            std::string utitle = std::string(selUnit->type == UnitType::Settler ? "Settler #" : "Warrior #") + std::to_string(selUnit->id);
            DrawText(utitle.c_str(), static_cast<int>(sx + 16), static_cast<int>(sy), 16, RAYWHITE);
            sy += 22.0f;
            std::string uinfo = "Pos (" + std::to_string(selUnit->x) + "," + std::to_string(selUnit->y) + ")  HP " +
                                std::to_string(selUnit->hp) + "  Moves " + std::to_string(selUnit->movesLeft);
            DrawText(uinfo.c_str(), static_cast<int>(sx + 16), static_cast<int>(sy), 14, LIGHTGRAY);
            sy += 28.0f;
            if (selUnit->type == UnitType::Settler) {
                if (drawButton(Rectangle{sx + 16, sy, sidebarW - 32, 34}, "Found City (F)", Color{46, 115, 78, 255}, Color{58, 145, 98, 255}, isMyTurn)) {
                    PacketWriter w(MsgType::FoundCity);
                    w.writeU32(selUnit->id);
                    w.writeString(name + "_City_" + std::to_string(cityCounter++));
                    conn.queuePacket(w.finalize());
                }
                sy += 44.0f;
            }
        } else if (selCity) {
            std::string ctitle = selCity->name + " (Pop " + std::to_string(selCity->pop) + ")";
            DrawText(ctitle.c_str(), static_cast<int>(sx + 16), static_cast<int>(sy), 16, RAYWHITE);
            sy += 22.0f;
            std::string cprod = std::string("Producing: ") + productionLabel(selCity->producing);
            DrawText(cprod.c_str(), static_cast<int>(sx + 16), static_cast<int>(sy), 14, GOLD);
            sy += 26.0f;

            ProductionType opts[3] = {ProductionType::Warrior, ProductionType::Settler, ProductionType::Monument};
            for (ProductionType pt : opts) {
                if (drawButton(Rectangle{sx + 16, sy, sidebarW - 32, 30}, productionLabel(pt), Color{52, 60, 76, 255}, Color{72, 84, 106, 255}, isMyTurn)) {
                    PacketWriter w(MsgType::SetProduction);
                    w.writeU32(selCity->id);
                    w.writeU8(static_cast<uint8_t>(pt));
                    conn.queuePacket(w.finalize());
                }
                sy += 36.0f;
            }
        } else {
            DrawText("Click a unit or city on map.", static_cast<int>(sx + 16), static_cast<int>(sy), 14, GRAY);
            sy += 24.0f;
            DrawText("WASD / Right-Drag: Pan | Wheel: Zoom", static_cast<int>(sx + 16), static_cast<int>(sy), 13, GRAY);
            sy += 28.0f;
        }

        // Scoreboard
        sy = std::max(sy + 12.0f, 270.0f);
        DrawText("Players", static_cast<int>(sx + 16), static_cast<int>(sy), 18, SKYBLUE);
        sy += 26.0f;
        for (const auto& p : view.players) {
            DrawCircle(static_cast<int>(sx + 24), static_cast<int>(sy + 8), 6.0f, playerColor(p.id));
            std::string pline = p.name + " : " + std::to_string(p.score) + (p.alive ? "" : " [ELIMINATED]");
            DrawText(pline.c_str(), static_cast<int>(sx + 38), static_cast<int>(sy), 15, p.alive ? RAYWHITE : GRAY);
            sy += 22.0f;
        }

        // Event Feed
        sy += 14.0f;
        DrawText("Event Log", static_cast<int>(sx + 16), static_cast<int>(sy), 18, SKYBLUE);
        sy += 24.0f;
        for (size_t i = 0; i < eventFeed.size() && sy < screenH - 72; ++i) {
            DrawText(eventFeed[i].c_str(), static_cast<int>(sx + 16), static_cast<int>(sy), 13, LIGHTGRAY);
            sy += 18.0f;
        }

        // End Turn Button at bottom of sidebar
        if (drawButton(Rectangle{sx + 16, static_cast<float>(screenH) - 56.0f, sidebarW - 32, 40},
                       isMyTurn ? "End Turn (Space)" : "Waiting...",
                       Color{41, 98, 178, 255}, Color{56, 125, 224, 255}, isMyTurn)) {
            PacketWriter w(MsgType::EndTurn);
            conn.queuePacket(w.finalize());
        }

        // Game Over overlay
        if (view.gameOver) {
            DrawRectangle(0, 0, screenW, screenH, Color{0, 0, 0, 150});
            std::string winnerName = "Player " + std::to_string(view.winnerId);
            for (const auto& p : view.players) {
                if (p.id == view.winnerId) winnerName = p.name;
            }
            std::string banner = "GAME OVER - Winner: " + winnerName;
            int bw = MeasureText(banner.c_str(), 32);
            int rw = MeasureText(view.gameOverReason.c_str(), 20);
            DrawText(banner.c_str(), (screenW - bw) / 2, screenH / 2 - 28, 32, GOLD);
            DrawText(view.gameOverReason.c_str(), (screenW - rw) / 2, screenH / 2 + 16, 20, RAYWHITE);
        }

        EndDrawing();
    }

    CloseWindow();
    return 0;
}
