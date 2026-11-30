#include "net_socket.hpp"
#include "protocol.hpp"

#include <algorithm>
#include <cmath>
#include <csignal>
#include <cstdlib>
#include <iostream>
#include <limits>
#include <poll.h>
#include <queue>
#include <set>
#include <sstream>
#include <string>
#include <vector>

using namespace civnet;

namespace {
    struct GridPos {
        int32_t x = 0;
        int32_t y = 0;
    };

    struct AStarNode {
        int32_t x = 0;
        int32_t y = 0;
        int32_t g = 0;
        int32_t f = 0;

        // Deterministic min-heap ordering: lowest f, then lowest h (= f - g), then y, then x
        bool operator>(const AStarNode& other) const {
            if (f != other.f) return f > other.f;
            int32_t h = f - g;
            int32_t otherH = other.f - other.g;
            if (h != otherH) return h > otherH;
            if (y != other.y) return y > other.y;
            return x > other.x;
        }
    };

    struct ClientUnit {
        uint32_t id, ownerId;
        UnitType type;
        int32_t x, y, hp, movesLeft;
    };

    struct ClientCity {
        uint32_t id, ownerId;
        std::string name;
        int32_t x, y, pop;
        ProductionType producing;
    };

    struct ClientPlayer {
        uint32_t id;
        std::string name;
        bool isBot, alive, endedTurn;
        int32_t score, science, culture;
    };

    struct ClientView {
        uint32_t myId = 0;
        uint32_t myToken = 0;
        int32_t turn = 0;
        uint32_t activePlayerId = 0;
        uint8_t turnMode = 0;
        bool gameOver = false;
        uint32_t winnerId = 0;
        int32_t width = 0;
        int32_t height = 0;
        std::vector<VisibilityState> fog;
        std::vector<TerrainType> terrain;
        std::vector<ClientPlayer> players;
        std::vector<ClientUnit> units;
        std::vector<ClientCity> cities;
    };

    struct BotTurnState {
        int32_t currentTurn = 0;
        bool endedTurn = false;
        bool awaitingCommandResult = false;
        uint32_t lastActedUnitId = 0;
        int cityCounter = 1;
        std::set<uint32_t> stuckUnits;
    };

    int32_t chebyshevDist(int32_t x1, int32_t y1, int32_t x2, int32_t y2) {
        return std::max(std::abs(x1 - x2), std::abs(y1 - y2));
    }

    int32_t tileIndex(const ClientView& v, int32_t x, int32_t y) {
        return y * v.width + x;
    }

    const ClientUnit* findUnitAt(const ClientView& v, int32_t x, int32_t y) {
        for (const auto& u : v.units) {
            if (u.x == x && u.y == y) return &u;
        }
        return nullptr;
    }

    bool canFoundCityAt(const ClientView& v, int32_t x, int32_t y) {
        for (const auto& c : v.cities) {
            if (chebyshevDist(c.x, c.y, x, y) <= 2) return false;
        }
        return true;
    }

    bool isTileTraversable(const ClientView& v, uint32_t movingUnitId,
        int32_t x, int32_t y,
        int32_t goalX, int32_t goalY,
        bool allowEnemyOnGoal) {
        if (x < 0 || x >= v.width || y < 0 || y >= v.height) return false;

        const size_t idx = static_cast<size_t>(tileIndex(v, x, y));
        // ClientView already masks Unexplored terrain; only avoid known Water tiles
        if (v.fog[idx] != VisibilityState::Unexplored && v.terrain[idx] == TerrainType::Water) {
            return false;
        }

        if (const ClientUnit* blocker = findUnitAt(v, x, y)) {
            if (blocker->id == movingUnitId) return true;
            if (blocker->ownerId == v.myId) {
                return false; // Cannot stack onto friendly units
            }
            if (allowEnemyOnGoal && x == goalX && y == goalY) {
                return true;
            }
            return false;
        }

        return true;
    }

    std::vector<GridPos> findPathAStar(const ClientView& v, uint32_t movingUnitId,
        int32_t startX, int32_t startY,
        int32_t goalX, int32_t goalY,
        bool allowEnemyOnGoal) {
        if (startX == goalX && startY == goalY) {
            return { {startX, startY} };
        }
        if (!isTileTraversable(v, movingUnitId, goalX, goalY, goalX, goalY, allowEnemyOnGoal)) {
            return {};
        }

        const size_t nTiles = static_cast<size_t>(v.width * v.height);
        const int32_t INF = std::numeric_limits<int32_t>::max();
        std::vector<int32_t> gScore(nTiles, INF);
        std::vector<int32_t> parent(nTiles, -1);
        std::vector<bool> closed(nTiles, false);

        std::priority_queue<AStarNode, std::vector<AStarNode>, std::greater<AStarNode>> open;

        const int32_t startIdx = tileIndex(v, startX, startY);
        const int32_t goalIdx = tileIndex(v, goalX, goalY);
        gScore[startIdx] = 0;
        open.push({ startX, startY, 0, chebyshevDist(startX, startY, goalX, goalY) });

        while (!open.empty()) {
            AStarNode cur = open.top();
            open.pop();

            const int32_t curIdx = tileIndex(v, cur.x, cur.y);
            if (closed[curIdx]) continue;
            closed[curIdx] = true;

            if (curIdx == goalIdx) {
                std::vector<GridPos> path;
                for (int32_t idx = goalIdx; idx != -1; idx = parent[idx]) {
                    path.push_back({ idx % v.width, idx / v.width });
                }
                std::reverse(path.begin(), path.end());
                return path;
            }

            // 8-directional neighbors matching server movement rules (Chebyshev distance 1)
            for (int32_t dy = -1; dy <= 1; ++dy) {
                for (int32_t dx = -1; dx <= 1; ++dx) {
                    if (dx == 0 && dy == 0) continue;
                    int32_t nx = cur.x + dx;
                    int32_t ny = cur.y + dy;
                    if (!isTileTraversable(v, movingUnitId, nx, ny, goalX, goalY, allowEnemyOnGoal)) {
                        continue;
                    }

                    const int32_t nextIdx = tileIndex(v, nx, ny);
                    if (closed[nextIdx]) continue;

                    const int32_t tentativeG = cur.g + 1;
                    if (tentativeG < gScore[nextIdx]) {
                        gScore[nextIdx] = tentativeG;
                        parent[nextIdx] = curIdx;
                        const int32_t h = chebyshevDist(nx, ny, goalX, goalY);
                        open.push({ nx, ny, tentativeG, tentativeG + h });
                    }
                }
            }
        }

        return {};
    }

    bool chooseBotTarget(const ClientView& v, const ClientUnit& unit,
        int32_t& outGoalX, int32_t& outGoalY,
        bool& outAllowEnemyOnGoal) {
        const int32_t INF = std::numeric_limits<int32_t>::max();
        outAllowEnemyOnGoal = false;

        if (unit.type == UnitType::Settler) {
            // Nearest passable (or unexplored) tile at least 3 tiles away from any known city
            int32_t bestDist = INF;
            bool found = false;
            for (int32_t y = 0; y < v.height; ++y) {
                for (int32_t x = 0; x < v.width; ++x) {
                    if (!isTileTraversable(v, unit.id, x, y, x, y, false)) continue;
                    if (!canFoundCityAt(v, x, y)) continue;
                    int32_t d = chebyshevDist(unit.x, unit.y, x, y);
                    if (d < bestDist) {
                        bestDist = d;
                        outGoalX = x;
                        outGoalY = y;
                        found = true;
                    }
                }
            }
            return found;
        }

        // Warrior priority 1: Nearest visible enemy unit (snapshot only includes visible enemies)
        int32_t bestDist = INF;
        bool found = false;
        for (const auto& other : v.units) {
            if (other.ownerId == v.myId) continue;
            int32_t d = chebyshevDist(unit.x, unit.y, other.x, other.y);
            if (d < bestDist) {
                bestDist = d;
                outGoalX = other.x;
                outGoalY = other.y;
                outAllowEnemyOnGoal = true;
                found = true;
            }
        }
        if (found) return true;

        // Warrior priority 2: Nearest known enemy city
        for (const auto& c : v.cities) {
            if (c.ownerId == v.myId) continue;
            int32_t d = chebyshevDist(unit.x, unit.y, c.x, c.y);
            if (d < bestDist) {
                bestDist = d;
                outGoalX = c.x;
                outGoalY = c.y;
                outAllowEnemyOnGoal = true;
                found = true;
            }
        }
        if (found) return true;

        // Warrior priority 3: Nearest unexplored tile to scout the map
        for (int32_t y = 0; y < v.height; ++y) {
            for (int32_t x = 0; x < v.width; ++x) {
                if (v.fog[static_cast<size_t>(tileIndex(v, x, y))] != VisibilityState::Unexplored) {
                    continue;
                }
                int32_t d = chebyshevDist(unit.x, unit.y, x, y);
                if (d < bestDist) {
                    bestDist = d;
                    outGoalX = x;
                    outGoalY = y;
                    outAllowEnemyOnGoal = false;
                    found = true;
                }
            }
        }
        if (found) return true;

        // Fallback: march toward map center
        outGoalX = v.width / 2;
        outGoalY = v.height / 2;
        return isTileTraversable(v, unit.id, outGoalX, outGoalY, outGoalX, outGoalY, false);
    }

    void parseSnapshot(PacketReader& r, ClientView& view) {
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
                case TerrainType::Grass: ch = '.'; break;
                case TerrainType::Plains: ch = ','; break;
                case TerrainType::Forest: ch = 'T'; break;
                case TerrainType::Hills: ch = '^'; break;
                case TerrainType::Water: ch = '~'; break;
                }
                for (const auto& c : v.cities) {
                    if (c.x == x && c.y == y) ch = (c.ownerId == v.myId) ? 'C' : 'c';
                }
                for (const auto& u : v.units) {
                    if (u.x == x && u.y == y) {
                        if (u.ownerId == v.myId) ch = (u.type == UnitType::Settler) ? 'S' : 'W';
                        else ch = (u.type == UnitType::Settler) ? 's' : 'w';
                    }
                }
                std::cout << ch;
            }
            std::cout << "\n";
        }
        std::cout << "Your Units:\n";
        for (const auto& u : v.units) {
            if (u.ownerId == v.myId) {
                std::cout << "  #" << u.id << " " << (u.type == UnitType::Settler ? "Settler" : "Warrior")
                    << " at (" << u.x << "," << u.y << ") HP=" << u.hp << " Moves=" << u.movesLeft << "\n";
            }
        }
        std::cout << "Your Cities:\n";
        for (const auto& c : v.cities) {
            if (c.ownerId == v.myId) {
                std::cout << "  #" << c.id << " " << c.name << " at (" << c.x << "," << c.y
                    << ") Pop=" << c.pop << "\n";
            }
        }
        std::cout << "Scores: ";
        for (const auto& p : v.players) {
            std::cout << p.name << "(ID " << p.id << ")=" << p.score << (p.alive ? "" : "[DEAD]") << "  ";
        }
        std::cout << "\n";
    }

    // Issues one A*-guided action per server snapshot so Fog of War updates between steps,
    // then ends the turn once all units have spent their moves or have no valid action.
    void stepExternalBotTurn(TcpConnection& conn, const ClientView& view,
        const std::string& botName, BotTurnState& state) {
        if (state.currentTurn != view.turn) {
            state.currentTurn = view.turn;
            state.endedTurn = false;
            state.awaitingCommandResult = false;
            state.lastActedUnitId = 0;
            state.stuckUnits.clear();
        }
        if (state.endedTurn || state.awaitingCommandResult) return;

        for (const auto& u : view.units) {
            if (u.ownerId != view.myId) continue;
            if (state.stuckUnits.count(u.id) != 0) continue;

            if (u.type == UnitType::Settler && canFoundCityAt(view, u.x, u.y)) {
                PacketWriter w(MsgType::FoundCity);
                w.writeU32(u.id);
                w.writeString(botName + "_City_" + std::to_string(state.cityCounter++));
                state.lastActedUnitId = u.id;
                state.awaitingCommandResult = true;
                conn.sendBlocking(w.finalize());
                return;
            }

            if (u.movesLeft <= 0) continue;

            // Attack adjacent visible enemy if Warrior
            if (u.type == UnitType::Warrior) {
                for (const auto& other : view.units) {
                    if (other.ownerId != view.myId &&
                        chebyshevDist(u.x, u.y, other.x, other.y) == 1) {
                        PacketWriter w(MsgType::AttackUnit);
                        w.writeU32(u.id);
                        w.writeI32(other.x);
                        w.writeI32(other.y);
                        state.lastActedUnitId = u.id;
                        state.awaitingCommandResult = true;
                        conn.sendBlocking(w.finalize());
                        return;
                    }
                }
            }

            // Compute A* path to best known target and send the next step
            int32_t goalX = 0;
            int32_t goalY = 0;
            bool allowEnemyOnGoal = false;
            if (chooseBotTarget(view, u, goalX, goalY, allowEnemyOnGoal)) {
                std::vector<GridPos> path = findPathAStar(
                    view, u.id, u.x, u.y, goalX, goalY, allowEnemyOnGoal);
                if (path.size() >= 2) {
                    const GridPos& next = path[1];
                    PacketWriter w(MsgType::MoveUnit);
                    w.writeU32(u.id);
                    w.writeI32(next.x);
                    w.writeI32(next.y);
                    state.lastActedUnitId = u.id;
                    state.awaitingCommandResult = true;
                    conn.sendBlocking(w.finalize());
                    return;
                }
            }

            state.stuckUnits.insert(u.id);
        }

        state.endedTurn = true;
        state.awaitingCommandResult = true;
        state.lastActedUnitId = 0;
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
    BotTurnState botState;

    while (true) {
        std::vector<uint8_t> raw;
        if (!conn.recvOneBlocking(raw, 200)) {
            if (!joined) continue;
            // In interactive mode, check stdin if it's our turn
            if (!botMode && !view.gameOver &&
                (view.turnMode == 1 || view.activePlayerId == view.myId)) {
                struct pollfd spfd { STDIN_FILENO, POLLIN, 0 };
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
                    }
                    else if (cmd == "move") {
                        uint32_t uid; int32_t x, y;
                        if (iss >> uid >> x >> y) {
                            PacketWriter w(MsgType::MoveUnit);
                            w.writeU32(uid); w.writeI32(x); w.writeI32(y);
                            conn.sendBlocking(w.finalize());
                        }
                    }
                    else if (cmd == "found") {
                        uint32_t uid; std::string cname;
                        if (iss >> uid >> cname) {
                            PacketWriter w(MsgType::FoundCity);
                            w.writeU32(uid); w.writeString(cname);
                            conn.sendBlocking(w.finalize());
                        }
                    }
                    else if (cmd == "attack") {
                        uint32_t uid; int32_t x, y;
                        if (iss >> uid >> x >> y) {
                            PacketWriter w(MsgType::AttackUnit);
                            w.writeU32(uid); w.writeI32(x); w.writeI32(y);
                            conn.sendBlocking(w.finalize());
                        }
                    }
                    else if (cmd == "prod") {
                        uint32_t cid; std::string item;
                        if (iss >> cid >> item) {
                            ProductionType pt = ProductionType::Warrior;
                            if (item == "settler") pt = ProductionType::Settler;
                            else if (item == "monument") pt = ProductionType::Monument;
                            PacketWriter w(MsgType::SetProduction);
                            w.writeU32(cid); w.writeU8(static_cast<uint8_t>(pt));
                            conn.sendBlocking(w.finalize());
                        }
                    }
                    else {
                        std::cout << "Commands: move <id> <x> <y> | found <id> <name> | attack <id> <x> <y> | prod <cityId> <warrior|settler|monument> | end | map | quit\n";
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
        }
        else if (type == MsgType::GameSnapshot) {
            parseSnapshot(r, view);
            if (!botMode) {
                printMap(view);
                if (view.activePlayerId == view.myId || view.turnMode == 1) {
                    std::cout << "Your turn! Enter command (or 'help'):\n> " << std::flush;
                }
            }
            else if (!view.gameOver &&
                (view.turnMode == 1 || view.activePlayerId == view.myId)) {
                stepExternalBotTurn(conn, view, name, botState);
            }
        }
        else if (type == MsgType::CommandResult) {
            bool ok = r.readBool();
            std::string msg = r.readString();
            if (!botMode || !ok) {
                std::cout << "[Server] " << (ok ? "OK: " : "ERR: ") << msg << "\n";
            }
            if (botMode) {
                botState.awaitingCommandResult = false;
                // If the server rejected a bot command, no new snapshot is sent; skip that unit and continue
                if (!ok && !view.gameOver &&
                    (view.turnMode == 1 || view.activePlayerId == view.myId)) {
                    if (botState.lastActedUnitId != 0) {
                        botState.stuckUnits.insert(botState.lastActedUnitId);
                        botState.lastActedUnitId = 0;
                    }
                    stepExternalBotTurn(conn, view, name, botState);
                }
            }
        }
        else if (type == MsgType::EventLog) {
            std::cout << "[Event] " << r.readString() << "\n";
        }
        else if (type == MsgType::GameOver) {
            uint32_t winner = r.readU32();
            std::string reason = r.readString();
            std::cout << "[Client] GAME OVER! Winner Player ID: " << winner << " (" << reason << ")\n";
            break;
        }
    }

    return 0;
}