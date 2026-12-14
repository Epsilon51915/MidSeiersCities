#include "game_state.hpp"
#include "net_socket.hpp"
#include "protocol.hpp"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <csignal>
#include <cstdlib>
#include <iostream>
#include <poll.h>
#include <random>
#include <string>
#include <vector>

using namespace civnet;

namespace {
volatile std::sig_atomic_t g_running = 1;
void onSignal(int) { g_running = 0; }

struct ClientSlot {
    TcpConnection conn;
    std::string addr;
    uint32_t playerId = 0;
};

std::vector<uint8_t> makeCommandResult(bool ok, const std::string& msg) {
    PacketWriter w(MsgType::CommandResult);
    w.writeBool(ok);
    w.writeString(msg);
    return w.finalize();
}

std::vector<uint8_t> makeEventLog(const std::string& msg) {
    PacketWriter w(MsgType::EventLog);
    w.writeString(msg);
    return w.finalize();
}

std::vector<uint8_t> makeTurnStarted(int32_t turn, uint32_t activeId) {
    PacketWriter w(MsgType::TurnStarted);
    w.writeI32(turn);
    w.writeU32(activeId);
    return w.finalize();
}

std::vector<uint8_t> makeGameOver(uint32_t winnerId, const std::string& reason) {
    PacketWriter w(MsgType::GameOver);
    w.writeU32(winnerId);
    w.writeString(reason);
    return w.finalize();
}

std::vector<uint8_t> makeAttackEffect(const AttackAnimEvent& ev) {
    PacketWriter w(MsgType::AttackEffect);
    w.writeU32(ev.attackerId);
    w.writeU32(ev.attackerOwnerId);
    w.writeU8(static_cast<uint8_t>(ev.attackerType));
    w.writeI32(ev.fromX);
    w.writeI32(ev.fromY);
    w.writeI32(ev.toX);
    w.writeI32(ev.toY);
    w.writeBool(ev.isRanged);
    w.writeI32(ev.damageDealt);
    return w.finalize();
}

void broadcastPacket(std::vector<ClientSlot>& clients, const std::vector<uint8_t>& pkt) {
    for (auto& c : clients) {
        if (c.playerId != 0 && c.conn.isOpen()) {
            c.conn.queuePacket(pkt);
        }
    }
}

void sendAttackEffects(std::vector<ClientSlot>& clients, GameWorld& world) {
    auto anims = world.takePendingAttackEvents();
    for (const auto& ev : anims) {
        auto pkt = makeAttackEffect(ev);
        for (auto& c : clients) {
            if (c.playerId != 0 && c.conn.isOpen()) {
                if (c.playerId == ev.attackerOwnerId ||
                    world.isTileVisibleTo(c.playerId, ev.fromX, ev.fromY) ||
                    world.isTileVisibleTo(c.playerId, ev.toX, ev.toY)) {
                    c.conn.queuePacket(pkt);
                }
            }
        }
    }
}

void sendSnapshotsToAll(std::vector<ClientSlot>& clients, const GameWorld& world) {
    for (auto& c : clients) {
        if (c.playerId != 0 && c.conn.isOpen()) {
            c.conn.queuePacket(world.serializeSnapshotFor(c.playerId));
        }
    }
}

void broadcastGameOverIfNeeded(const GameWorld& world, std::vector<ClientSlot>& clients, bool& gameOverSent) {
    if (world.isGameOver() && !gameOverSent) {
        gameOverSent = true;
        const PlayerState* w = world.findPlayer(world.winnerId());
        std::string wName = w ? w->name : "Unknown";
        std::cout << "[Server] Game Over! Winner: " << wName << " (" << world.gameOverReason() << ")\n";
        broadcastPacket(clients, makeGameOver(world.winnerId(), world.gameOverReason()));
    }
}

void processBotsIfNeeded(GameWorld& world, std::vector<ClientSlot>& clients, bool& gameOverSent) {
    if (!world.isStarted() || world.isGameOver()) {
        broadcastGameOverIfNeeded(world, clients, gameOverSent);
        return;
    }

    int safety = 0;
    while (!world.isGameOver() && safety++ < 32) {
        bool anyBotActed = false;
        if (world.turnMode() == TurnMode::Sequential) {
            PlayerState* active = world.findPlayer(world.activePlayerId());
            if (active && active->isBot && active->alive) {
                bool turnAdv = false;
                auto evs = world.runBotTurn(active->id, turnAdv);
                sendAttackEffects(clients, world);
                for (const auto& e : evs) {
                    std::cout << "[Event] " << e << "\n";
                    broadcastPacket(clients, makeEventLog(e));
                }
                broadcastPacket(clients, makeTurnStarted(world.currentTurn(), world.activePlayerId()));
                anyBotActed = true;
            }
        } else {
            for (const auto& p : world.players()) {
                if (p.isBot && p.alive && !p.endedTurn) {
                    bool turnAdv = false;
                    auto evs = world.runBotTurn(p.id, turnAdv);
                    sendAttackEffects(clients, world);
                    for (const auto& e : evs) {
                        std::cout << "[Event] " << e << "\n";
                        broadcastPacket(clients, makeEventLog(e));
                    }
                    if (turnAdv) {
                        broadcastPacket(clients, makeTurnStarted(world.currentTurn(), world.activePlayerId()));
                    }
                    anyBotActed = true;
                }
            }
        }
        if (!anyBotActed) break;
    }

    sendSnapshotsToAll(clients, world);
    broadcastGameOverIfNeeded(world, clients, gameOverSent);
}

std::string toLowerStr(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) {
        return static_cast<char>(std::tolower(c));
    });
    return s;
}
} // namespace

int main(int argc, char* argv[]) {
    std::signal(SIGINT, onSignal);
    std::signal(SIGPIPE, SIG_IGN);

    uint16_t port = 7777;
    int expectedRemote = 1;
    int inProcBots = 1;
    int maxTurns = 20;
    uint32_t seed = 0;
    bool hasSeed = false;
    bool hasSizeFlag = false;
    std::string worldSizeName = "small";
    int32_t mapWidth = 16;
    int32_t mapHeight = 12;
    TurnMode mode = TurnMode::Sequential;
    MapType mapType = MapType::Random;

    auto applyWorldSize = [&](const std::string& raw) {
        std::string s = toLowerStr(raw);
        if (s == "2" || s == "normal" || s == "n" || s == "medium") {
            worldSizeName = "Normal";
            mapWidth = 32;
            mapHeight = 24;
        } else if (s == "3" || s == "large" || s == "l") {
            worldSizeName = "Large";
            mapWidth = 64;
            mapHeight = 48;
        } else {
            worldSizeName = "Small";
            mapWidth = 16;
            mapHeight = 12;
        }
    };

    for (int i = 1; i < argc; ++i) {
        std::string arg = argv[i];
        if (arg == "--port" && i + 1 < argc) port = static_cast<uint16_t>(std::stoi(argv[++i]));
        else if (arg == "--players" && i + 1 < argc) expectedRemote = std::stoi(argv[++i]);
        else if (arg == "--bots" && i + 1 < argc) inProcBots = std::stoi(argv[++i]);
        else if (arg == "--turns" && i + 1 < argc) maxTurns = std::stoi(argv[++i]);
        else if (arg == "--seed" && i + 1 < argc) { seed = static_cast<uint32_t>(std::stoul(argv[++i])); hasSeed = true; }
        else if (arg == "--size" && i + 1 < argc) { applyWorldSize(argv[++i]); hasSizeFlag = true; }
        else if (arg == "--mode" && i + 1 < argc) {
            std::string m = argv[++i];
            mode = (m == "simultaneous") ? TurnMode::Simultaneous : TurnMode::Sequential;
        } else if (arg == "--map" && i + 1 < argc) {
            std::string mt = argv[++i];
            if (mt == "continents") mapType = MapType::Continents;
            else if (mt == "pangaea") mapType = MapType::Pangaea;
            else if (mt == "archipelago") mapType = MapType::Archipelago;
            else if (mt == "highlands") mapType = MapType::Highlands;
            else mapType = MapType::Random;
        }
    }

    if (!hasSizeFlag) {
        std::cout << "Select world size:\n"
                  << "  1) Small  (16x12)\n"
                  << "  2) Normal (32x24, 2x Small)\n"
                  << "  3) Large  (64x48, 4x Small)\n"
                  << "Choice [1-3 or small/normal/large, default 1]: " << std::flush;
        std::string choice;
        if (std::getline(std::cin, choice) && !choice.empty()) {
            applyWorldSize(choice);
        } else {
            applyWorldSize("small");
        }
    }

    if (!hasSeed) {
        std::random_device rd;
        seed = rd() ^ static_cast<uint32_t>(std::chrono::high_resolution_clock::now().time_since_epoch().count());
    }

    TcpListener listener;
    std::string err;
    if (!listener.listenOn(port, err)) {
        std::cerr << "Failed to listen on port " << port << ": " << err << "\n";
        return 1;
    }

    GameWorld world(mapWidth, mapHeight, seed, maxTurns, mode, mapType);
    std::vector<ClientSlot> clients;
    bool gameOverSent = false;
    bool hasGameOverTime = false;
    std::chrono::steady_clock::time_point gameOverTime;

    std::cout << "[Server] Listening on port " << port
              << " | remote_players=" << expectedRemote
              << " | inproc_bots=" << inProcBots
              << " | max_turns=" << maxTurns
              << " | mode=" << (mode == TurnMode::Sequential ? "sequential" : "simultaneous")
              << " | size=" << worldSizeName << "(" << mapWidth << "x" << mapHeight << ")"
              << " | map=" << mapTypeName(world.resolvedMapType())
              << " | seed=" << world.seed() << "\n";

    int connectedRemote = 0;

    while (g_running) {
        std::vector<pollfd> pfds;
        pfds.push_back({listener.fd(), POLLIN, 0});
        for (const auto& c : clients) {
            short ev = POLLIN | (c.conn.hasPendingWrites() ? POLLOUT : 0);
            pfds.push_back({c.conn.fd(), ev, 0});
        }

        int rc = ::poll(pfds.data(), pfds.size(), 100);
        if (rc < 0) {
            if (errno == EINTR) continue;
            break;
        }

        if (pfds[0].revents & POLLIN) {
            TcpConnection newConn;
            std::string peer;
            while (listener.acceptOne(newConn, peer)) {
                std::cout << "[Server] Accepted connection from " << peer << "\n";
                clients.push_back({std::move(newConn), peer, 0});
            }
        }

        for (size_t i = 0; i < clients.size();) {
            short rev = (i + 1 < pfds.size()) ? pfds[i + 1].revents : 0;
            bool alive = true;

            if (rev & (POLLERR | POLLHUP | POLLNVAL)) {
                alive = false;
            }
            if (alive && (rev & POLLIN)) {
                std::vector<std::vector<uint8_t>> payloads;
                if (!clients[i].conn.readIncoming(payloads)) {
                    alive = false;
                } else {
                    for (const auto& raw : payloads) {
                        try {
                            PacketReader r(raw.data(), raw.size());
                            MsgType type = static_cast<MsgType>(r.readU8());

                            if (type == MsgType::JoinRequest) {
                                uint32_t protoVer = r.readU32();
                                std::string name = r.readString();
                                uint32_t reqToken = r.readU32();

                                if (protoVer != PROTOCOL_VERSION) {
                                    clients[i].conn.queuePacket(makeCommandResult(false, "Protocol version mismatch"));
                                    continue;
                                }

                                PlayerState* existing = nullptr;
                                if (reqToken != 0) {
                                    for (auto& p : world.players()) {
                                        if (!p.isBot && p.sessionToken == reqToken) {
                                            existing = &p;
                                            break;
                                        }
                                    }
                                }

                                if (existing) {
                                    clients[i].playerId = existing->id;
                                    existing->connected = true;
                                    PacketWriter w(MsgType::JoinAccept);
                                    w.writeU32(existing->id);
                                    w.writeU32(existing->sessionToken);
                                    w.writeI32(world.width());
                                    w.writeI32(world.height());
                                    clients[i].conn.queuePacket(w.finalize());
                                    std::cout << "[Server] Player '" << existing->name << "' reconnected.\n";
                                    if (world.isStarted()) {
                                        clients[i].conn.queuePacket(world.serializeSnapshotFor(existing->id));
                                        if (world.isGameOver()) {
                                            clients[i].conn.queuePacket(makeGameOver(world.winnerId(), world.gameOverReason()));
                                        }
                                    }
                                } else if (world.isStarted()) {
                                    clients[i].conn.queuePacket(makeCommandResult(false, "Game already started"));
                                } else {
                                    uint32_t pid = world.addPlayer(name, false);
                                    PlayerState* ps = world.findPlayer(pid);
                                    ps->connected = true;
                                    clients[i].playerId = pid;
                                    ++connectedRemote;

                                    PacketWriter w(MsgType::JoinAccept);
                                    w.writeU32(pid);
                                    w.writeU32(ps->sessionToken);
                                    w.writeI32(world.width());
                                    w.writeI32(world.height());
                                    clients[i].conn.queuePacket(w.finalize());
                                    std::cout << "[Server] Player '" << name << "' joined as ID " << pid
                                              << " (token=" << ps->sessionToken << ")\n";

                                    if (connectedRemote >= expectedRemote) {
                                        for (int b = 0; b < inProcBots; ++b) {
                                            world.addPlayer("Bot_" + std::to_string(b + 1), true);
                                        }
                                        world.startGame();
                                        std::cout << "[Server] Lobby full. Game started!\n";
                                        broadcastPacket(clients, makeTurnStarted(world.currentTurn(), world.activePlayerId()));
                                        sendSnapshotsToAll(clients, world);
                                        processBotsIfNeeded(world, clients, gameOverSent);
                                    }
                                }
                            } else if (type == MsgType::Ping) {
                                PacketWriter w(MsgType::Pong);
                                clients[i].conn.queuePacket(w.finalize());
                            } else if (clients[i].playerId == 0) {
                                clients[i].conn.queuePacket(makeCommandResult(false, "Must JoinRequest first"));
                            } else if (type == MsgType::StartGame && !world.isStarted()) {
                                for (int b = 0; b < inProcBots; ++b) {
                                    world.addPlayer("Bot_" + std::to_string(b + 1), true);
                                }
                                world.startGame();
                                broadcastPacket(clients, makeTurnStarted(world.currentTurn(), world.activePlayerId()));
                                sendSnapshotsToAll(clients, world);
                                processBotsIfNeeded(world, clients, gameOverSent);
                            } else if (type == MsgType::MoveUnit) {
                                uint32_t uid = r.readU32();
                                int32_t tx = r.readI32();
                                int32_t ty = r.readI32();
                                auto res = world.moveUnit(clients[i].playerId, uid, tx, ty);
                                clients[i].conn.queuePacket(makeCommandResult(res.ok, res.message));
                                for (const auto& ev : res.broadcastEvents) broadcastPacket(clients, makeEventLog(ev));
                                if (res.ok) {
                                    sendSnapshotsToAll(clients, world);
                                    broadcastGameOverIfNeeded(world, clients, gameOverSent);
                                }
                            } else if (type == MsgType::FoundCity) {
                                uint32_t uid = r.readU32();
                                std::string cname = r.readString();
                                auto res = world.foundCity(clients[i].playerId, uid, cname);
                                clients[i].conn.queuePacket(makeCommandResult(res.ok, res.message));
                                for (const auto& ev : res.broadcastEvents) broadcastPacket(clients, makeEventLog(ev));
                                if (res.ok) sendSnapshotsToAll(clients, world);
                            } else if (type == MsgType::DevelopTile) {
                                uint32_t uid = r.readU32();
                                auto res = world.developTile(clients[i].playerId, uid);
                                clients[i].conn.queuePacket(makeCommandResult(res.ok, res.message));
                                for (const auto& ev : res.broadcastEvents) broadcastPacket(clients, makeEventLog(ev));
                                if (res.ok) sendSnapshotsToAll(clients, world);
                            } else if (type == MsgType::ConstructBuilding) {
                                uint32_t uid = r.readU32();
                                BuildingType bt = static_cast<BuildingType>(r.readU8());
                                auto res = world.constructBuilding(clients[i].playerId, uid, bt);
                                clients[i].conn.queuePacket(makeCommandResult(res.ok, res.message));
                                for (const auto& ev : res.broadcastEvents) broadcastPacket(clients, makeEventLog(ev));
                                if (res.ok) sendSnapshotsToAll(clients, world);
                            } else if (type == MsgType::SelectTech) {
                                TechId tid = static_cast<TechId>(r.readU8());
                                auto res = world.selectTech(clients[i].playerId, tid);
                                clients[i].conn.queuePacket(makeCommandResult(res.ok, res.message));
                                for (const auto& ev : res.broadcastEvents) broadcastPacket(clients, makeEventLog(ev));
                                if (res.ok) sendSnapshotsToAll(clients, world);
                            } else if (type == MsgType::AttackUnit) {
                                uint32_t uid = r.readU32();
                                int32_t tx = r.readI32();
                                int32_t ty = r.readI32();
                                auto res = world.attackUnit(clients[i].playerId, uid, tx, ty);
                                clients[i].conn.queuePacket(makeCommandResult(res.ok, res.message));
                                sendAttackEffects(clients, world);
                                for (const auto& ev : res.broadcastEvents) broadcastPacket(clients, makeEventLog(ev));
                                if (res.ok) {
                                    sendSnapshotsToAll(clients, world);
                                    broadcastGameOverIfNeeded(world, clients, gameOverSent);
                                }
                            } else if (type == MsgType::SetProduction) {
                                uint32_t cid = r.readU32();
                                ProductionType pt = static_cast<ProductionType>(r.readU8());
                                auto res = world.setProduction(clients[i].playerId, cid, pt);
                                clients[i].conn.queuePacket(makeCommandResult(res.ok, res.message));
                                if (res.ok) sendSnapshotsToAll(clients, world);
                            } else if (type == MsgType::EndTurn) {
                                bool turnAdv = false;
                                auto res = world.endTurn(clients[i].playerId, turnAdv);
                                clients[i].conn.queuePacket(makeCommandResult(res.ok, res.message));
                                for (const auto& ev : res.broadcastEvents) broadcastPacket(clients, makeEventLog(ev));
                                if (res.ok) {
                                    broadcastPacket(clients, makeTurnStarted(world.currentTurn(), world.activePlayerId()));
                                    sendSnapshotsToAll(clients, world);
                                    processBotsIfNeeded(world, clients, gameOverSent);
                                }
                            }
                        } catch (const std::exception& ex) {
                            clients[i].conn.queuePacket(makeCommandResult(false, std::string("Malformed packet: ") + ex.what()));
                        }
                    }
                }
            }

            if (alive && clients[i].conn.hasPendingWrites()) {
                if (!clients[i].conn.flushWrites()) alive = false;
            }

            if (!alive) {
                if (clients[i].playerId != 0) {
                    if (PlayerState* ps = world.findPlayer(clients[i].playerId)) {
                        ps->connected = false;
                        std::cout << "[Server] Player '" << ps->name << "' disconnected (token=" << ps->sessionToken << ").\n";
                    }
                }
                clients.erase(clients.begin() + static_cast<ptrdiff_t>(i));
            } else {
                ++i;
            }
        }

        if (world.isGameOver()) {
            broadcastGameOverIfNeeded(world, clients, gameOverSent);
            if (!hasGameOverTime) {
                hasGameOverTime = true;
                gameOverTime = std::chrono::steady_clock::now();
            }
            bool pending = false;
            for (const auto& c : clients) {
                if (c.conn.hasPendingWrites()) pending = true;
            }
            auto elapsedMs = std::chrono::duration_cast<std::chrono::milliseconds>(
                std::chrono::steady_clock::now() - gameOverTime).count();
            if (!pending && (clients.empty() || elapsedMs >= 1500)) {
                break;
            }
        }
    }

    std::cout << "[Server] Shutting down cleanly.\n";
    return 0;
}