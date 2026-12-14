#include "net_socket.hpp"
#include "protocol.hpp"

#include <csignal>
#include <cstdlib>
#include <iostream>
#include <poll.h>
#include <sstream>
#include <string>
#include <vector>

using namespace civnet;

namespace {
struct ClientUnit {
    uint32_t id, ownerId;
    UnitType type;
    int32_t x, y, hp, movesLeft, buildsLeft;
};

struct ClientCity {
    uint32_t id, ownerId;
    std::string name;
    int32_t x, y, pop;
    ProductionType producing;
    int32_t productionStored = 0;
    int32_t hp = CITY_MAX_HP;
};

struct ClientPlayer {
    uint32_t id;
    std::string name;
    bool isBot, alive, endedTurn;
    int32_t score, gold, wood, iron, science, culture, buildersBuilt;
    uint32_t techMask = 0;
    TechId activeTech = TechId::None;
    int32_t activeTechProgress = 0;
    int32_t sciencePerTurn = 0;
};

struct ClientView {
    uint32_t myId = 0;
    uint32_t myToken = 0;
    int32_t turn = 0;
    uint32_t activePlayerId = 0;
    uint8_t turnMode = 0;
    bool gameOver = false;
    uint32_t winnerId = 0;
    std::string gameOverReason;
    int32_t width = 0;
    int32_t height = 0;
    std::vector<VisibilityState> fog;
    std::vector<TerrainType> terrain;
    std::vector<ResourceType> resources;
    std::vector<bool> developed;
    std::vector<uint32_t> tileOwners;
    std::vector<BuildingType> buildings;
    std::vector<ClientPlayer> players;
    std::vector<ClientUnit> units;
    std::vector<ClientCity> cities;
};

void parseSnapshot(PacketReader& r, ClientView& view) {
    view.turn = r.readI32();
    view.activePlayerId = r.readU32();
    view.turnMode = r.readU8();
    view.gameOver = r.readBool();
    view.winnerId = r.readU32();
    view.gameOverReason = r.readString();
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

char unitGlyph(UnitType t, bool mine) {
    char c = 'W';
    switch (t) {
        case UnitType::Settler:     c = 'S'; break;
        case UnitType::Warrior:     c = 'W'; break;
        case UnitType::Swordsman:   c = 'M'; break;
        case UnitType::Archer:      c = 'A'; break;
        case UnitType::Crossbowman: c = 'X'; break;
        case UnitType::Defender:    c = 'D'; break;
        case UnitType::Knight:      c = 'K'; break;
        case UnitType::Builder:     c = 'B'; break;
        case UnitType::Constructor: c = 'N'; break;
    }
    return mine ? c : static_cast<char>(c + ('a' - 'A'));
}

void printMap(const ClientView& v) {
    std::cout << "\n=== Turn " << v.turn << " (Active Player ID: " << v.activePlayerId
              << ", You: " << v.myId << ") ===\n   ";
    for (int32_t x = 0; x < v.width; ++x) std::cout << (x % 10);
    std::cout << "\n";
    for (int32_t y = 0; y < v.height; ++y) {
        std::cout << (y < 10 ? " " : "") << y << " ";
        for (int32_t x = 0; x < v.width; ++x) {
            size_t idx = static_cast<size_t>(y * v.width + x);
            if (v.fog[idx] == VisibilityState::Unexplored) {
                std::cout << '?';
                continue;
            }
            char ch = '.';
            switch (v.terrain[idx]) {
                case TerrainType::Grass:    ch = '.'; break;
                case TerrainType::Plains:   ch = ','; break;
                case TerrainType::Forest:   ch = 'T'; break;
                case TerrainType::Hills:    ch = '^'; break;
                case TerrainType::Water:    ch = '~'; break;
                case TerrainType::Mountain: ch = 'M'; break;
            }
            for (const auto& c : v.cities) {
                if (c.x == x && c.y == y) ch = (c.ownerId == v.myId) ? 'C' : 'c';
            }
            for (const auto& u : v.units) {
                if (u.x == x && u.y == y) {
                    ch = unitGlyph(u.type, u.ownerId == v.myId);
                }
            }
            std::cout << ch;
        }
        std::cout << "\n";
    }
    std::cout << "Your Units:\n";
    for (const auto& u : v.units) {
        if (u.ownerId == v.myId) {
            std::cout << "  #" << u.id << " " << unitTypeName(u.type)
                      << " at (" << u.x << "," << u.y << ") HP=" << u.hp
                      << " Moves=" << u.movesLeft;
            if (u.type == UnitType::Builder || u.type == UnitType::Constructor) {
                std::cout << " Builds=" << u.buildsLeft << "/" << BUILDER_MAX_BUILDS;
            }
            std::cout << "\n";
        }
    }
    std::cout << "Your Cities:\n";
    for (const auto& c : v.cities) {
        if (c.ownerId == v.myId) {
            std::cout << "  #" << c.id << " " << c.name << " at (" << c.x << "," << c.y
                      << ") HP=" << c.hp << "/" << CITY_MAX_HP
                      << " Pop=" << c.pop << " Prod=" << c.productionStored << "/" << productionCost(c.producing)
                      << " (" << productionName(c.producing) << ")\n";
        }
    }
    std::cout << "Scores: ";
    for (const auto& p : v.players) {
        std::cout << p.name << "(ID " << p.id << ")=" << p.score << (p.alive ? "" : "[DEAD]") << "  ";
    }
    std::cout << "\n";
}

void runExternalBotTurn(TcpConnection& conn, const ClientView& view) {
    for (const auto& u : view.units) {
        if (u.ownerId != view.myId) continue;
        if (u.type == UnitType::Settler) {
            PacketWriter w(MsgType::FoundCity);
            w.writeU32(u.id);
            w.writeString("NetBot_Capital");
            conn.sendBlocking(w.finalize());
            continue;
        }
        int32_t dx = (u.x < view.width / 2) ? 1 : (u.x > view.width / 2 ? -1 : 0);
        int32_t dy = (u.y < view.height / 2) ? 1 : (u.y > view.height / 2 ? -1 : 0);
        int32_t nx = u.x + dx;
        int32_t ny = u.y + dy;
        if (u.movesLeft > 0 && (dx != 0 || dy != 0) &&
            nx >= 0 && nx < view.width && ny >= 0 && ny < view.height) {
            size_t nIdx = static_cast<size_t>(ny * view.width + nx);
            int32_t cost = (view.fog[nIdx] == VisibilityState::Unexplored) ? 1 : terrainMoveCost(view.terrain[nIdx]);
            if (cost > 0 && u.movesLeft >= cost) {
                PacketWriter w(MsgType::MoveUnit);
                w.writeU32(u.id);
                w.writeI32(nx);
                w.writeI32(ny);
                conn.sendBlocking(w.finalize());
            }
        }
    }
    PacketWriter endW(MsgType::EndTurn);
    conn.sendBlocking(endW.finalize());
}
} // namespace

int main(int argc, char* argv[]) {
    std::signal(SIGPIPE, SIG_IGN);
    std::string host = "127.0.0.1";
    uint16_t port = 7777;
    std::string name = "Player1";
    uint32_t token = 0;
    bool botMode = false;

    for (int i = 1; i < argc; ++i) {
        std::string arg = argv[i];
        if (arg == "--host" && i + 1 < argc) host = argv[++i];
        else if (arg == "--port" && i + 1 < argc) port = static_cast<uint16_t>(std::stoi(argv[++i]));
        else if (arg == "--name" && i + 1 < argc) name = argv[++i];
        else if (arg == "--token" && i + 1 < argc) token = static_cast<uint32_t>(std::stoul(argv[++i]));
        else if (arg == "--bot") botMode = true;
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

    ClientView view;
    bool joined = false;
    int lastBotTurnActed = 0;

    while (true) {
        std::vector<uint8_t> raw;
        if (!conn.recvOneBlocking(raw, 200)) {
            if (!joined) continue;
            if (!botMode && !view.gameOver &&
                (view.turnMode == 1 || view.activePlayerId == view.myId)) {
                struct pollfd spfd{STDIN_FILENO, POLLIN, 0};
                if (::poll(&spfd, 1, 50) > 0) {
                    std::string line;
                    if (!std::getline(std::cin, line)) break;
                    std::istringstream iss(line);
                    std::string cmd;
                    iss >> cmd;
                    if (cmd == "quit") break;
                    else if (cmd == "map" || cmd == "status") printMap(view);
                    else if (cmd == "end") {
                        PacketWriter w(MsgType::EndTurn);
                        conn.sendBlocking(w.finalize());
                    } else if (cmd == "move") {
                        uint32_t uid; int32_t x, y;
                        if (iss >> uid >> x >> y) {
                            PacketWriter w(MsgType::MoveUnit);
                            w.writeU32(uid); w.writeI32(x); w.writeI32(y);
                            conn.sendBlocking(w.finalize());
                        }
                    } else if (cmd == "found") {
                        uint32_t uid; std::string cname;
                        if (iss >> uid >> cname) {
                            PacketWriter w(MsgType::FoundCity);
                            w.writeU32(uid); w.writeString(cname);
                            conn.sendBlocking(w.finalize());
                        }
                    } else if (cmd == "attack") {
                        uint32_t uid; int32_t x, y;
                        if (iss >> uid >> x >> y) {
                            PacketWriter w(MsgType::AttackUnit);
                            w.writeU32(uid); w.writeI32(x); w.writeI32(y);
                            conn.sendBlocking(w.finalize());
                        }
                    } else if (cmd == "develop") {
                        uint32_t uid;
                        if (iss >> uid) {
                            PacketWriter w(MsgType::DevelopTile);
                            w.writeU32(uid);
                            conn.sendBlocking(w.finalize());
                        }
                    } else if (cmd == "build") {
                        uint32_t uid; std::string bname;
                        if (iss >> uid >> bname) {
                            BuildingType bt = (bname == "academy") ? BuildingType::Academy : BuildingType::Library;
                            PacketWriter w(MsgType::ConstructBuilding);
                            w.writeU32(uid);
                            w.writeU8(static_cast<uint8_t>(bt));
                            conn.sendBlocking(w.finalize());
                        }
                    } else if (cmd == "tech") {
                        int tid = 0;
                        if (iss >> tid) {
                            PacketWriter w(MsgType::SelectTech);
                            w.writeU8(static_cast<uint8_t>(tid));
                            conn.sendBlocking(w.finalize());
                        } else {
                            for (uint8_t t = 1; t <= TECH_COUNT; ++t) {
                                TechId th = static_cast<TechId>(t);
                                std::cout << "  " << static_cast<int>(t) << ") " << techName(th)
                                          << " (" << techCost(th) << " Sci) - " << techUnlockDesc(th) << "\n";
                            }
                        }
                    } else if (cmd == "prod") {
                        uint32_t cid; std::string item;
                        if (iss >> cid >> item) {
                            ProductionType pt = ProductionType::Warrior;
                            if (item == "settler") pt = ProductionType::Settler;
                            else if (item == "monument") pt = ProductionType::Monument;
                            else if (item == "archer") pt = ProductionType::Archer;
                            else if (item == "defender") pt = ProductionType::Defender;
                            else if (item == "builder") pt = ProductionType::Builder;
                            else if (item == "constructor") pt = ProductionType::Constructor;
                            else if (item == "swordsman") pt = ProductionType::Swordsman;
                            else if (item == "crossbowman") pt = ProductionType::Crossbowman;
                            else if (item == "knight") pt = ProductionType::Knight;
                            PacketWriter w(MsgType::SetProduction);
                            w.writeU32(cid); w.writeU8(static_cast<uint8_t>(pt));
                            conn.sendBlocking(w.finalize());
                        }
                    } else {
                        std::cout << "Commands: move <id> <x> <y> | found <id> <name> | attack <id> <x> <y> | prod <cityId> <warrior|archer|defender|settler|monument> | end | map | quit\n";
                    }
                }
            }
            continue;
        }

        PacketReader r(raw.data(), raw.size());
        MsgType type = static_cast<MsgType>(r.readU8());
        if (type == MsgType::JoinAccept) {
            view.myId = r.readU32();
            view.myToken = r.readU32();
            view.width = r.readI32();
            view.height = r.readI32();
            joined = true;
            std::cout << "[Client] Joined as Player ID " << view.myId << " (reconnect token=" << view.myToken << ")\n";
        } else if (type == MsgType::GameSnapshot) {
            parseSnapshot(r, view);
            if (!botMode) {
                printMap(view);
                if (view.activePlayerId == view.myId || view.turnMode == 1) {
                    std::cout << "Your turn! Enter command (or 'help'):\n> " << std::flush;
                }
            } else if (!view.gameOver && lastBotTurnActed != view.turn &&
                       (view.turnMode == 1 || view.activePlayerId == view.myId)) {
                lastBotTurnActed = view.turn;
                runExternalBotTurn(conn, view);
            }
        } else if (type == MsgType::CommandResult) {
            bool ok = r.readBool();
            std::string msg = r.readString();
            if (!botMode || !ok) {
                std::cout << "[Server] " << (ok ? "OK: " : "ERR: ") << msg << "\n";
            }
        } else if (type == MsgType::EventLog) {
            std::cout << "[Event] " << r.readString() << "\n";
        } else if (type == MsgType::GameOver) {
            uint32_t winner = r.readU32();
            std::string reason = r.readString();
            std::cout << "[Client] GAME OVER! Winner Player ID: " << winner << " (" << reason << ")\n";
            break;
        }
    }

    return 0;
}