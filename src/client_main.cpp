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
    constexpr int32_t MINIMAX_DEPTH = 3;

    struct GridPos {
        int32_t x = 0;
        int32_t y = 0;
    };

    enum class BotActionType : uint8_t {
        Wait = 0,
        Move = 1,
        Attack = 2,
        FoundCity = 3
    };

    struct BotAction {
        BotActionType type = BotActionType::Wait;
        uint32_t unitId = 0;
        int32_t targetX = 0;
        int32_t targetY = 0;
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
        std::set<uint32_t> configuredCities;
    };

    struct SimState {
        int32_t width = 0;
        int32_t height = 0;
        int32_t turn = 1;
        uint32_t botId = 0;
        uint32_t focusUnitId = 0;
        int32_t objectiveX = 0;
        int32_t objectiveY = 0;
        bool hasObjective = false;
        int32_t bonusCulture = 0;

        std::vector<TerrainType> terrain;
        std::vector<VisibilityState> fog;
        std::vector<ClientUnit> units;
        std::vector<ClientCity> cities;

        int32_t tileIndex(int32_t x, int32_t y) const { return y * width + x; }

        static int32_t chebyshev(int32_t x1, int32_t y1, int32_t x2, int32_t y2) {
            return std::max(std::abs(x1 - x2), std::abs(y1 - y2));
        }

        static int32_t unitStrength(UnitType t) {
            return (t == UnitType::Warrior) ? 25 : 0;
        }

        bool isKnownPassable(int32_t x, int32_t y) const {
            if (x < 0 || x >= width || y < 0 || y >= height) return false;
            const size_t idx = static_cast<size_t>(tileIndex(x, y));
            return !(fog[idx] != VisibilityState::Unexplored && terrain[idx] == TerrainType::Water);
        }

        ClientUnit* findUnitById(uint32_t id) {
            for (auto& u : units) {
                if (u.id == id) return &u;
            }
            return nullptr;
        }

        const ClientUnit* findUnitById(uint32_t id) const {
            for (const auto& u : units) {
                if (u.id == id) return &u;
            }
            return nullptr;
        }

        ClientUnit* findUnitAt(int32_t x, int32_t y) {
            for (auto& u : units) {
                if (u.x == x && u.y == y) return &u;
            }
            return nullptr;
        }

        const ClientUnit* findUnitAt(int32_t x, int32_t y) const {
            for (const auto& u : units) {
                if (u.x == x && u.y == y) return &u;
            }
            return nullptr;
        }

        ClientCity* findCityAt(int32_t x, int32_t y) {
            for (auto& c : cities) {
                if (c.x == x && c.y == y) return &c;
            }
            return nullptr;
        }

        const ClientCity* findCityAt(int32_t x, int32_t y) const {
            for (const auto& c : cities) {
                if (c.x == x && c.y == y) return &c;
            }
            return nullptr;
        }

        bool canFoundCityAt(int32_t x, int32_t y) const {
            if (!isKnownPassable(x, y) || findCityAt(x, y) != nullptr) return false;
            for (const auto& c : cities) {
                if (chebyshev(c.x, c.y, x, y) <= 2) return false;
            }
            return true;
        }

        int32_t scoreSettlementSite(int32_t x, int32_t y) const {
            int32_t landTiles = 0;
            for (int32_t dy = -1; dy <= 1; ++dy) {
                for (int32_t dx = -1; dx <= 1; ++dx) {
                    if (isKnownPassable(x + dx, y + dy)) ++landTiles;
                }
            }
            int32_t terrainBonus = 0;
            const size_t idx = static_cast<size_t>(tileIndex(x, y));
            if (fog[idx] != VisibilityState::Unexplored) {
                TerrainType t = terrain[idx];
                if (t == TerrainType::Grass) terrainBonus = 14;
                else if (t == TerrainType::Plains) terrainBonus = 12;
                else if (t == TerrainType::Forest) terrainBonus = 10;
                else if (t == TerrainType::Hills) terrainBonus = 8;
            }
            int32_t enemyPenalty = 0;
            for (const auto& u : units) {
                if (u.ownerId != botId && u.type == UnitType::Warrior) {
                    int32_t d = chebyshev(u.x, u.y, x, y);
                    if (d <= 2) enemyPenalty += (3 - d) * 35;
                }
            }
            return landTiles * 6 + terrainBonus - enemyPenalty;
        }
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
            int32_t bestScore = std::numeric_limits<int32_t>::min();
            bool found = false;
            for (int32_t y = 0; y < v.height; ++y) {
                for (int32_t x = 0; x < v.width; ++x) {
                    if (!isTileTraversable(v, unit.id, x, y, x, y, false)) continue;
                    if (!canFoundCityAt(v, x, y)) continue;

                    int32_t landAround = 0;
                    for (int32_t dy = -1; dy <= 1; ++dy) {
                        for (int32_t dx = -1; dx <= 1; ++dx) {
                            int32_t nx = x + dx;
                            int32_t ny = y + dy;
                            if (nx >= 0 && nx < v.width && ny >= 0 && ny < v.height) {
                                size_t nidx = static_cast<size_t>(tileIndex(v, nx, ny));
                                if (v.fog[nidx] == VisibilityState::Unexplored || v.terrain[nidx] != TerrainType::Water) {
                                    ++landAround;
                                }
                            }
                        }
                    }
                    int32_t threatPenalty = 0;
                    for (const auto& other : v.units) {
                        if (other.ownerId != v.myId && other.type == UnitType::Warrior) {
                            int32_t ed = chebyshevDist(other.x, other.y, x, y);
                            if (ed <= 2) threatPenalty += (3 - ed) * 40;
                        }
                    }

                    int32_t d = chebyshevDist(unit.x, unit.y, x, y);
                    int32_t siteScore = landAround * 6 - d * 18 - threatPenalty;
                    if (siteScore > bestScore) {
                        bestScore = siteScore;
                        outGoalX = x;
                        outGoalY = y;
                        found = true;
                    }
                }
            }
            return found;
        }

        // Wounded Warrior priority: retreat to nearest friendly city to heal
        if (unit.hp <= 35) {
            int32_t bestDist = INF;
            bool found = false;
            for (const auto& c : v.cities) {
                if (c.ownerId != v.myId) continue;
                int32_t d = chebyshevDist(unit.x, unit.y, c.x, c.y);
                if (d < bestDist) {
                    bestDist = d;
                    outGoalX = c.x;
                    outGoalY = c.y;
                    found = true;
                }
            }
            if (found) return true;
        }

        // Warrior priority 1: Defend threatened friendly city
        int32_t bestDist = INF;
        bool found = false;
        for (const auto& c : v.cities) {
            if (c.ownerId != v.myId) continue;
            for (const auto& other : v.units) {
                if (other.ownerId == v.myId) continue;
                if (chebyshevDist(c.x, c.y, other.x, other.y) <= 3) {
                    int32_t d = chebyshevDist(unit.x, unit.y, other.x, other.y);
                    if (d < bestDist) {
                        bestDist = d;
                        outGoalX = other.x;
                        outGoalY = other.y;
                        outAllowEnemyOnGoal = true;
                        found = true;
                    }
                }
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

        // Warrior priority 3: Nearest visible enemy unit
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

        // Warrior priority 4: Nearest unexplored tile to scout the map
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

    void applySimAction(SimState& state, const BotAction& action) {
        if (action.type == BotActionType::Wait) return;

        ClientUnit* actor = state.findUnitById(action.unitId);
        if (!actor) return;

        if (action.type == BotActionType::FoundCity) {
            if (actor->type != UnitType::Settler || !state.canFoundCityAt(actor->x, actor->y)) return;
            ClientCity c;
            c.id = 100000u + static_cast<uint32_t>(state.cities.size());
            c.ownerId = actor->ownerId;
            c.x = actor->x;
            c.y = actor->y;
            c.pop = 1;
            c.producing = ProductionType::Warrior;
            state.cities.push_back(c);

            uint32_t removeId = actor->id;
            state.units.erase(
                std::remove_if(state.units.begin(), state.units.end(),
                    [removeId](const ClientUnit& u) { return u.id == removeId; }),
                state.units.end());
            return;
        }

        if (action.type == BotActionType::Move) {
            if (!state.isKnownPassable(action.targetX, action.targetY)) return;
            if (state.findUnitAt(action.targetX, action.targetY) != nullptr) return;
            actor->x = action.targetX;
            actor->y = action.targetY;
            actor->movesLeft = std::max(0, actor->movesLeft - 1);

            if (ClientCity* city = state.findCityAt(actor->x, actor->y)) {
                if (city->ownerId != actor->ownerId && actor->type == UnitType::Warrior) {
                    city->ownerId = actor->ownerId;
                }
            }
            return;
        }

        if (action.type == BotActionType::Attack) {
            ClientUnit* def = state.findUnitAt(action.targetX, action.targetY);
            int32_t attStr = SimState::unitStrength(actor->type);
            if (!def || def->ownerId == actor->ownerId || attStr <= 0) return;

            int32_t defStr = SimState::unitStrength(def->type);
            actor->movesLeft = 0;
            int32_t attDmg = std::max(10, 30 + (attStr - defStr));
            int32_t defDmg = (defStr > 0) ? std::max(0, 20 + (defStr - attStr) / 2) : 0;
            def->hp -= attDmg;
            actor->hp -= defDmg;

            uint32_t actorId = actor->id;
            uint32_t defId = def->id;
            bool defDied = (def->hp <= 0);
            bool actorDied = (actor->hp <= 0);

            if (defDied && !actorDied) {
                actor->x = action.targetX;
                actor->y = action.targetY;
                if (ClientCity* city = state.findCityAt(actor->x, actor->y)) {
                    if (city->ownerId != actor->ownerId) {
                        city->ownerId = actor->ownerId;
                    }
                }
            }

            state.units.erase(
                std::remove_if(state.units.begin(), state.units.end(),
                    [actorId, defId, actorDied, defDied](const ClientUnit& u) {
                        return (actorDied && u.id == actorId) || (defDied && u.id == defId);
                    }),
                state.units.end());
        }
    }

    int32_t evaluateSimState(const SimState& state) {
        int32_t score = state.bonusCulture * 12;

        for (const auto& c : state.cities) {
            int32_t cityVal = 260 + c.pop * 35 + state.scoreSettlementSite(c.x, c.y);
            if (c.ownerId == state.botId) score += cityVal;
            else score -= cityVal;
        }

        for (const auto& u : state.units) {
            const bool isFriendly = (u.ownerId == state.botId);
            int32_t unitVal = (u.type == UnitType::Warrior ? 140 : 120) + u.hp * 2;

            if (isFriendly && u.hp < 100) {
                if (const ClientCity* c = state.findCityAt(u.x, u.y); c && c->ownerId == state.botId) {
                    unitVal += 25;
                }
            }

            if (isFriendly && u.type == UnitType::Settler) {
                for (const auto& other : state.units) {
                    if (other.ownerId != state.botId && other.type == UnitType::Warrior) {
                        int32_t d = SimState::chebyshev(u.x, u.y, other.x, other.y);
                        if (d <= 1) unitVal -= 180;
                        else if (d == 2) unitVal -= 45;
                    }
                }
            }

            if (isFriendly) score += unitVal;
            else score -= unitVal;
        }

        if (state.hasObjective) {
            if (const ClientUnit* focus = state.findUnitById(state.focusUnitId)) {
                int32_t dist = SimState::chebyshev(focus->x, focus->y, state.objectiveX, state.objectiveY);
                score -= dist * 16;
                if (focus->type == UnitType::Warrior && dist <= 1) {
                    score += 18;
                }
            }
        }

        for (const auto& c : state.cities) {
            if (c.ownerId != state.botId) continue;
            for (const auto& u : state.units) {
                if (u.ownerId != state.botId && u.type == UnitType::Warrior) {
                    int32_t d = SimState::chebyshev(c.x, c.y, u.x, u.y);
                    if (d <= 2) score -= (3 - d) * 30;
                }
            }
        }

        return score;
    }

    std::vector<BotAction> generateUnitActions(const SimState& state, uint32_t unitId,
        bool preferCardinalWhenFar) {
        std::vector<BotAction> actions;
        const ClientUnit* u = state.findUnitById(unitId);
        if (!u) {
            actions.push_back({ BotActionType::Wait, unitId, 0, 0 });
            return actions;
        }

        if (u->type == UnitType::Settler && state.canFoundCityAt(u->x, u->y)) {
            actions.push_back({ BotActionType::FoundCity, u->id, u->x, u->y });
        }

        if (u->type == UnitType::Warrior) {
            for (int32_t dy = -1; dy <= 1; ++dy) {
                for (int32_t dx = -1; dx <= 1; ++dx) {
                    if (dx == 0 && dy == 0) continue;
                    int32_t nx = u->x + dx;
                    int32_t ny = u->y + dy;
                    if (const ClientUnit* target = state.findUnitAt(nx, ny)) {
                        if (target->ownerId != u->ownerId) {
                            actions.push_back({ BotActionType::Attack, u->id, nx, ny });
                        }
                    }
                }
            }
        }

        static constexpr int32_t kCardinal[4][2] = { {0, -1}, {1, 0}, {0, 1}, {-1, 0} };
        static constexpr int32_t kAllDirs[8][2] = {
            {0, -1}, {1, 0}, {0, 1}, {-1, 0},
            {-1, -1}, {1, -1}, {1, 1}, {-1, 1}
        };

        const int count = preferCardinalWhenFar ? 4 : 8;
        for (int i = 0; i < count; ++i) {
            int32_t dx = preferCardinalWhenFar ? kCardinal[i][0] : kAllDirs[i][0];
            int32_t dy = preferCardinalWhenFar ? kCardinal[i][1] : kAllDirs[i][1];
            int32_t nx = u->x + dx;
            int32_t ny = u->y + dy;
            if (!state.isKnownPassable(nx, ny)) continue;
            if (state.findUnitAt(nx, ny) != nullptr) continue;
            actions.push_back({ BotActionType::Move, u->id, nx, ny });
        }

        actions.push_back({ BotActionType::Wait, u->id, u->x, u->y });
        return actions;
    }

    uint32_t findMostRelevantEnemyUnit(const SimState& state) {
        const ClientUnit* focus = state.findUnitById(state.focusUnitId);
        uint32_t bestId = 0;
        int32_t bestDist = std::numeric_limits<int32_t>::max();

        for (const auto& u : state.units) {
            if (u.ownerId == state.botId) continue;
            int32_t d = std::numeric_limits<int32_t>::max();
            if (focus) {
                d = std::min(d, SimState::chebyshev(u.x, u.y, focus->x, focus->y));
            }
            for (const auto& c : state.cities) {
                if (c.ownerId == state.botId) {
                    d = std::min(d, SimState::chebyshev(u.x, u.y, c.x, c.y));
                }
            }
            if (d <= 4 && d < bestDist) {
                bestDist = d;
                bestId = u.id;
            }
        }
        return bestId;
    }

    int32_t minimaxAlphaBeta(const SimState& state, int32_t depth,
        int32_t alpha, int32_t beta, bool maximizing) {
        if (depth <= 0) {
            return evaluateSimState(state);
        }

        if (maximizing) {
            const ClientUnit* focus = state.findUnitById(state.focusUnitId);
            if (!focus) return evaluateSimState(state);

            auto actions = generateUnitActions(state, focus->id, true);
            int32_t bestVal = std::numeric_limits<int32_t>::min();
            for (const auto& act : actions) {
                SimState next = state;
                applySimAction(next, act);
                int32_t val = minimaxAlphaBeta(next, depth - 1, alpha, beta, false);
                bestVal = std::max(bestVal, val);
                alpha = std::max(alpha, bestVal);
                if (beta <= alpha) break;
            }
            return bestVal;
        }
        else {
            uint32_t enemyId = findMostRelevantEnemyUnit(state);
            if (enemyId == 0) {
                return evaluateSimState(state);
            }

            auto actions = generateUnitActions(state, enemyId, true);
            int32_t bestVal = std::numeric_limits<int32_t>::max();
            for (const auto& act : actions) {
                SimState next = state;
                applySimAction(next, act);
                int32_t val = minimaxAlphaBeta(next, depth - 1, alpha, beta, true);
                bestVal = std::min(bestVal, val);
                beta = std::min(beta, bestVal);
                if (beta <= alpha) break;
            }
            return bestVal;
        }
    }

    int32_t productionCost(ProductionType prod) {
        switch (prod) {
        case ProductionType::Warrior: return 15;
        case ProductionType::Settler: return 25;
        case ProductionType::Monument: return 20;
        default: return 9999;
        }
    }

    ProductionType chooseCityProductionMinimax(const ClientView& v, const ClientCity& city) {
        SimState base;
        base.width = v.width;
        base.height = v.height;
        base.turn = v.turn;
        base.botId = v.myId;
        base.terrain = v.terrain;
        base.fog = v.fog;
        base.units = v.units;
        base.cities = v.cities;

        int32_t myWarriors = 0;
        int32_t mySettlers = 0;
        int32_t visibleEnemies = 0;
        int32_t nearestEnemyToCity = std::numeric_limits<int32_t>::max();
        for (const auto& u : v.units) {
            if (u.ownerId == v.myId) {
                if (u.type == UnitType::Warrior) ++myWarriors;
                else ++mySettlers;
            }
            else {
                ++visibleEnemies;
                nearestEnemyToCity = std::min(nearestEnemyToCity, chebyshevDist(city.x, city.y, u.x, u.y));
            }
        }

        int32_t myCities = 0;
        for (const auto& c : v.cities) {
            if (c.ownerId == v.myId) ++myCities;
        }

        bool hasValidSettleSpot = false;
        for (int32_t y = 0; y < v.height && !hasValidSettleSpot; ++y) {
            for (int32_t x = 0; x < v.width && !hasValidSettleSpot; ++x) {
                if (base.canFoundCityAt(x, y)) hasValidSettleSpot = true;
            }
        }

        const int32_t prodPerTurn = 3 + city.pop * 2;
        const ProductionType candidates[3] = {
            ProductionType::Warrior,
            ProductionType::Settler,
            ProductionType::Monument
        };

        ProductionType bestProd = ProductionType::Warrior;
        int32_t bestScore = std::numeric_limits<int32_t>::min();

        for (ProductionType prod : candidates) {
            int32_t turnsToBuild = (productionCost(prod) + prodPerTurn - 1) / prodPerTurn;
            SimState sim = base;
            int32_t strategicAdjust = -turnsToBuild * 15;

            if (prod == ProductionType::Warrior) {
                ClientUnit spawned{ 900001u, v.myId, UnitType::Warrior, city.x, city.y, 100, 2 };
                sim.units.push_back(spawned);
                sim.focusUnitId = spawned.id;
                if (nearestEnemyToCity <= 4) strategicAdjust += 140;
                if (myWarriors <= visibleEnemies) strategicAdjust += 90;
                if (myWarriors < myCities + 1) strategicAdjust += 60;
            }
            else if (prod == ProductionType::Settler) {
                if (!hasValidSettleSpot || mySettlers >= 1 || myCities >= 3) {
                    strategicAdjust -= 320;
                }
                else {
                    ClientUnit spawned{ 900002u, v.myId, UnitType::Settler, city.x, city.y, 100, 2 };
                    sim.units.push_back(spawned);
                    sim.focusUnitId = spawned.id;
                    strategicAdjust += 135;
                    if (nearestEnemyToCity <= 3) strategicAdjust -= 180;
                }
            }
            else if (prod == ProductionType::Monument) {
                sim.bonusCulture += 10;
                if (myWarriors >= std::max(2, visibleEnemies + 1) && nearestEnemyToCity > 4) {
                    strategicAdjust += 110;
                }
            }

            int32_t eval = minimaxAlphaBeta(
                sim, 1,
                std::numeric_limits<int32_t>::min(),
                std::numeric_limits<int32_t>::max(),
                false);
            int32_t totalScore = eval + strategicAdjust;
            if (totalScore > bestScore) {
                bestScore = totalScore;
                bestProd = prod;
            }
        }

        return bestProd;
    }

    BotAction chooseUnitActionMinimax(const ClientView& v, const ClientUnit& unit) {
        SimState root;
        root.width = v.width;
        root.height = v.height;
        root.turn = v.turn;
        root.botId = v.myId;
        root.focusUnitId = unit.id;
        root.terrain = v.terrain;
        root.fog = v.fog;
        root.units = v.units;
        root.cities = v.cities;

        int32_t goalX = 0;
        int32_t goalY = 0;
        bool allowEnemyOnGoal = false;
        root.hasObjective = chooseBotTarget(v, unit, goalX, goalY, allowEnemyOnGoal);
        root.objectiveX = goalX;
        root.objectiveY = goalY;

        bool hasAStarStep = false;
        GridPos aStarNext{ unit.x, unit.y };
        if (root.hasObjective) {
            auto path = findPathAStar(v, unit.id, unit.x, unit.y, goalX, goalY, allowEnemyOnGoal);
            if (path.size() >= 2) {
                aStarNext = path[1];
                hasAStarStep = true;
            }
        }

        auto rootActions = generateUnitActions(root, unit.id, false);
        BotAction bestAction{ BotActionType::Wait, unit.id, unit.x, unit.y };
        int32_t bestScore = std::numeric_limits<int32_t>::min();
        int32_t alpha = std::numeric_limits<int32_t>::min();
        const int32_t beta = std::numeric_limits<int32_t>::max();

        for (const auto& act : rootActions) {
            SimState next = root;
            applySimAction(next, act);

            int32_t val = minimaxAlphaBeta(next, MINIMAX_DEPTH - 1, alpha, beta, false);
            if (hasAStarStep && act.type == BotActionType::Move &&
                act.targetX == aStarNext.x && act.targetY == aStarNext.y) {
                val += 24;
            }

            if (val > bestScore) {
                bestScore = val;
                bestAction = act;
            }
            alpha = std::max(alpha, bestScore);
        }

        return bestAction;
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

    // Issues one Minimax-guided action per server snapshot (city production, settling,
    // combat, or A*-guided movement), then ends the turn once all units are done.
    void stepExternalBotTurn(TcpConnection& conn, const ClientView& view,
        const std::string& botName, BotTurnState& state) {
        if (state.currentTurn != view.turn) {
            state.currentTurn = view.turn;
            state.endedTurn = false;
            state.awaitingCommandResult = false;
            state.lastActedUnitId = 0;
            state.stuckUnits.clear();
            state.configuredCities.clear();
        }
        if (state.endedTurn || state.awaitingCommandResult) return;

        // 1. Configure city production via Minimax
        for (const auto& c : view.cities) {
            if (c.ownerId != view.myId) continue;
            if (state.configuredCities.count(c.id) != 0) continue;
            state.configuredCities.insert(c.id);

            ProductionType bestProd = chooseCityProductionMinimax(view, c);
            if (bestProd != c.producing) {
                PacketWriter w(MsgType::SetProduction);
                w.writeU32(c.id);
                w.writeU8(static_cast<uint8_t>(bestProd));
                state.lastActedUnitId = 0;
                state.awaitingCommandResult = true;
                conn.sendBlocking(w.finalize());
                return;
            }
        }

        // 2. Choose each unit's next action via Minimax + A*
        for (const auto& u : view.units) {
            if (u.ownerId != view.myId) continue;
            if (state.stuckUnits.count(u.id) != 0) continue;
            if (u.movesLeft <= 0 && !(u.type == UnitType::Settler && canFoundCityAt(view, u.x, u.y))) {
                continue;
            }

            BotAction action = chooseUnitActionMinimax(view, u);
            if (action.type == BotActionType::FoundCity) {
                PacketWriter w(MsgType::FoundCity);
                w.writeU32(u.id);
                w.writeString(botName + "_City_" + std::to_string(state.cityCounter++));
                state.lastActedUnitId = u.id;
                state.awaitingCommandResult = true;
                conn.sendBlocking(w.finalize());
                return;
            }
            if (action.type == BotActionType::Attack && u.movesLeft > 0) {
                PacketWriter w(MsgType::AttackUnit);
                w.writeU32(u.id);
                w.writeI32(action.targetX);
                w.writeI32(action.targetY);
                state.lastActedUnitId = u.id;
                state.awaitingCommandResult = true;
                conn.sendBlocking(w.finalize());
                return;
            }
            if (action.type == BotActionType::Move && u.movesLeft > 0) {
                PacketWriter w(MsgType::MoveUnit);
                w.writeU32(u.id);
                w.writeI32(action.targetX);
                w.writeI32(action.targetY);
                state.lastActedUnitId = u.id;
                state.awaitingCommandResult = true;
                conn.sendBlocking(w.finalize());
                return;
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