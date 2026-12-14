#include "game_state.hpp"

#include <algorithm>
#include <cmath>
#include <limits>
#include <queue>
#include <sstream>

namespace civnet {

namespace {
constexpr int32_t SIGHT_RADIUS = 2;
constexpr int32_t MINIMAX_DEPTH = 3;

struct AStarNode {
    int32_t x = 0;
    int32_t y = 0;
    int32_t g = 0;
    int32_t f = 0;

    bool operator>(const AStarNode& other) const {
        if (f != other.f) return f > other.f;
        int32_t h = f - g;
        int32_t otherH = other.f - other.g;
        if (h != otherH) return h > otherH;
        if (y != other.y) return y > other.y;
        return x > other.x;
    }
};

Unit makeUnitStats(uint32_t id, uint32_t ownerId, UnitType type, int32_t x, int32_t y) {
    Unit u;
    u.id = id;
    u.ownerId = ownerId;
    u.type = type;
    u.x = x;
    u.y = y;
    u.maxMoves = unitMaxMoves(type);
    u.movesLeft = u.maxMoves;
    u.hp = unitMaxHp(type);
    u.maxHp = unitMaxHp(type);
    u.strength = unitBaseStrength(type);
    if (type == UnitType::Builder) u.buildsLeft = BUILDER_MAX_BUILDS;
    else if (type == UnitType::Constructor) u.buildsLeft = CONSTRUCTOR_MAX_BUILDS;
    else u.buildsLeft = 0;
    return u;
}

struct SimState {
    int32_t width = 0;
    int32_t height = 0;
    int32_t turn = 1;
    int32_t maxTurns = 20;
    uint32_t botId = 0;
    uint32_t focusUnitId = 0;
    int32_t objectiveX = 0;
    int32_t objectiveY = 0;
    bool hasObjective = false;
    int32_t bonusCulture = 0;

    std::vector<TerrainType> tiles;
    std::vector<VisibilityState> fog;
    std::vector<Unit> units;
    std::vector<City> cities;

    int32_t tileIndex(int32_t x, int32_t y) const { return y * width + x; }

    static int32_t chebyshev(int32_t x1, int32_t y1, int32_t x2, int32_t y2) {
        return std::max(std::abs(x1 - x2), std::abs(y1 - y2));
    }

    TerrainType knownTerrainAt(int32_t x, int32_t y) const {
        if (x < 0 || x >= width || y < 0 || y >= height) return TerrainType::Grass;
        const int32_t idx = tileIndex(x, y);
        return (fog[idx] == VisibilityState::Unexplored) ? TerrainType::Grass : tiles[idx];
    }

    bool isKnownPassable(int32_t x, int32_t y) const {
        if (x < 0 || x >= width || y < 0 || y >= height) return false;
        const int32_t idx = tileIndex(x, y);
        if (fog[idx] == VisibilityState::Unexplored) return true;
        return terrainMoveCost(tiles[idx]) > 0;
    }

    int32_t knownMoveCost(int32_t x, int32_t y) const {
        if (x < 0 || x >= width || y < 0 || y >= height) return -1;
        const int32_t idx = tileIndex(x, y);
        if (fog[idx] == VisibilityState::Unexplored) return 1;
        return terrainMoveCost(tiles[idx]);
    }

    Unit* findUnitById(uint32_t id) {
        for (auto& u : units) {
            if (u.id == id) return &u;
        }
        return nullptr;
    }

    const Unit* findUnitById(uint32_t id) const {
        for (const auto& u : units) {
            if (u.id == id) return &u;
        }
        return nullptr;
    }

    Unit* findUnitAt(int32_t x, int32_t y) {
        for (auto& u : units) {
            if (u.x == x && u.y == y) return &u;
        }
        return nullptr;
    }

    const Unit* findUnitAt(int32_t x, int32_t y) const {
        for (const auto& u : units) {
            if (u.x == x && u.y == y) return &u;
        }
        return nullptr;
    }

    City* findCityAt(int32_t x, int32_t y) {
        for (auto& c : cities) {
            if (c.x == x && c.y == y) return &c;
        }
        return nullptr;
    }

    const City* findCityAt(int32_t x, int32_t y) const {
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
        if (fog[tileIndex(x, y)] != VisibilityState::Unexplored) {
            TerrainType t = tiles[tileIndex(x, y)];
            if (t == TerrainType::Grass) terrainBonus = 14;
            else if (t == TerrainType::Plains) terrainBonus = 12;
            else if (t == TerrainType::Forest) terrainBonus = 10;
            else if (t == TerrainType::Hills) terrainBonus = 8;
        }
        int32_t enemyPenalty = 0;
        for (const auto& u : units) {
            if (u.ownerId != botId && u.strength > 0) {
                int32_t d = chebyshev(u.x, u.y, x, y);
                if (d <= 2) enemyPenalty += (3 - d) * 35;
            }
        }
        return landTiles * 6 + terrainBonus - enemyPenalty;
    }
};

void applySimAction(SimState& state, const BotAction& action) {
    if (action.type == BotActionType::Wait) return;

    Unit* actor = state.findUnitById(action.unitId);
    if (!actor) return;

    if (action.type == BotActionType::FoundCity) {
        if (actor->type != UnitType::Settler || !state.canFoundCityAt(actor->x, actor->y)) return;
        City c;
        c.id = 100000u + static_cast<uint32_t>(state.cities.size());
        c.ownerId = actor->ownerId;
        c.x = actor->x;
        c.y = actor->y;
        c.population = 1;
        c.producing = ProductionType::Warrior;
        c.hp = CITY_MAX_HP;
        state.cities.push_back(c);

        uint32_t removeId = actor->id;
        state.units.erase(
            std::remove_if(state.units.begin(), state.units.end(),
                           [removeId](const Unit& u) { return u.id == removeId; }),
            state.units.end());
        return;
    }

    if (action.type == BotActionType::Move) {
        int32_t cost = state.knownMoveCost(action.targetX, action.targetY);
        if (cost <= 0 || actor->movesLeft < cost) return;
        if (state.findUnitAt(action.targetX, action.targetY) != nullptr) return;
        if (City* city = state.findCityAt(action.targetX, action.targetY)) {
            if (city->ownerId != actor->ownerId && city->hp > 0) return;
        }
        actor->x = action.targetX;
        actor->y = action.targetY;
        actor->movesLeft = std::max(0, actor->movesLeft - cost);

        if (City* city = state.findCityAt(actor->x, actor->y)) {
            if (city->ownerId != actor->ownerId && actor->strength > 0 && city->hp <= 0) {
                city->ownerId = actor->ownerId;
                city->hp = CITY_MAX_HP / 2;
            }
        }
        return;
    }

    if (action.type == BotActionType::Attack) {
        if (actor->strength <= 0) return;
        int32_t dist = SimState::chebyshev(actor->x, actor->y, action.targetX, action.targetY);
        int32_t maxRange = unitAttackRange(actor->type);
        if (dist < 1 || dist > maxRange) return;

        TerrainType attTerrain = state.knownTerrainAt(actor->x, actor->y);
        TerrainType defTerrain = state.knownTerrainAt(action.targetX, action.targetY);

        if (Unit* def = state.findUnitAt(action.targetX, action.targetY)) {
            if (def->ownerId == actor->ownerId) return;
            actor->movesLeft = 0;
            CombatPreview cp = computeUnitCombat(actor->type, def->type, attTerrain, defTerrain, dist);
            def->hp -= cp.attackerDeals;
            actor->hp -= cp.defenderDeals;

            uint32_t actorId = actor->id;
            uint32_t defId = def->id;
            bool defDied = (def->hp <= 0);
            bool actorDied = (actor->hp <= 0);

            if (defDied && !actorDied && dist == 1) {
                City* city = state.findCityAt(action.targetX, action.targetY);
                if (!city || city->ownerId == actor->ownerId || city->hp <= 0) {
                    actor->x = action.targetX;
                    actor->y = action.targetY;
                    if (city && city->ownerId != actor->ownerId) {
                        city->ownerId = actor->ownerId;
                        city->hp = CITY_MAX_HP / 2;
                    }
                }
            }

            state.units.erase(
                std::remove_if(state.units.begin(), state.units.end(),
                               [actorId, defId, actorDied, defDied](const Unit& u) {
                                   return (actorDied && u.id == actorId) || (defDied && u.id == defId);
                               }),
                state.units.end());
            return;
        }

        if (City* city = state.findCityAt(action.targetX, action.targetY)) {
            if (city->ownerId == actor->ownerId) return;
            actor->movesLeft = 0;
            CombatPreview cp = computeCityCombat(actor->type, city->population, attTerrain, defTerrain, dist);
            city->hp -= cp.attackerDeals;
            actor->hp -= cp.defenderDeals;

            uint32_t actorId = actor->id;
            bool actorDied = (actor->hp <= 0);
            if (city->hp <= 0) {
                if (dist == 1 && !actorDied) {
                    city->ownerId = actor->ownerId;
                    city->hp = CITY_MAX_HP / 2;
                    actor->x = action.targetX;
                    actor->y = action.targetY;
                } else {
                    city->hp = 0;
                }
            }
            if (actorDied) {
                state.units.erase(
                    std::remove_if(state.units.begin(), state.units.end(),
                                   [actorId](const Unit& u) { return u.id == actorId; }),
                    state.units.end());
            }
        }
    }
}

int32_t evaluateSimState(const SimState& state) {
    int32_t score = state.bonusCulture * 12;

    for (const auto& c : state.cities) {
        int32_t cityVal = 200 + c.hp + c.population * 35 + state.scoreSettlementSite(c.x, c.y);
        if (c.ownerId == state.botId) score += cityVal;
        else score -= cityVal;
    }

    for (const auto& u : state.units) {
        const bool isFriendly = (u.ownerId == state.botId);
        int32_t baseVal = 120;
        if (u.type == UnitType::Builder) baseVal = 110;
        else if (u.type == UnitType::Constructor) baseVal = 115;
        else if (u.type == UnitType::Warrior) baseVal = 140;
        else if (u.type == UnitType::Archer) baseVal = 150;
        else if (u.type == UnitType::Defender) baseVal = 155;
        else if (u.type == UnitType::Swordsman) baseVal = 185;
        else if (u.type == UnitType::Crossbowman) baseVal = 190;
        else if (u.type == UnitType::Knight) baseVal = 210;
        int32_t unitVal = baseVal + u.hp * 2;

        if (isFriendly && u.hp < u.maxHp) {
            if (const City* c = state.findCityAt(u.x, u.y); c && c->ownerId == state.botId) {
                unitVal += 25;
            }
        }

        if (isFriendly && u.type == UnitType::Settler) {
            for (const auto& other : state.units) {
                if (other.ownerId != state.botId && other.strength > 0) {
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
        if (const Unit* focus = state.findUnitById(state.focusUnitId)) {
            int32_t dist = SimState::chebyshev(focus->x, focus->y, state.objectiveX, state.objectiveY);
            score -= dist * 16;
            if (focus->strength > 0 && dist <= unitAttackRange(focus->type)) {
                score += 18;
            }
        }
    }

    for (const auto& c : state.cities) {
        if (c.ownerId != state.botId) continue;
        for (const auto& u : state.units) {
            if (u.ownerId != state.botId && u.strength > 0) {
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
    const Unit* u = state.findUnitById(unitId);
    if (!u) {
        actions.push_back({BotActionType::Wait, unitId, 0, 0});
        return actions;
    }

    if (u->type == UnitType::Settler && state.canFoundCityAt(u->x, u->y)) {
        actions.push_back({BotActionType::FoundCity, u->id, u->x, u->y});
    }

    int32_t range = unitAttackRange(u->type);
    if (range > 0 && u->strength > 0 && u->movesLeft > 0) {
        for (int32_t dy = -range; dy <= range; ++dy) {
            for (int32_t dx = -range; dx <= range; ++dx) {
                if (dx == 0 && dy == 0) continue;
                int32_t nx = u->x + dx;
                int32_t ny = u->y + dy;
                if (const Unit* target = state.findUnitAt(nx, ny)) {
                    if (target->ownerId != u->ownerId) {
                        actions.push_back({BotActionType::Attack, u->id, nx, ny});
                    }
                } else if (const City* city = state.findCityAt(nx, ny)) {
                    if (city->ownerId != u->ownerId) {
                        actions.push_back({BotActionType::Attack, u->id, nx, ny});
                    }
                }
            }
        }
    }

    static constexpr int32_t kCardinal[4][2] = {{0, -1}, {1, 0}, {0, 1}, {-1, 0}};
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
        int32_t cost = state.knownMoveCost(nx, ny);
        if (cost <= 0 || u->movesLeft < cost) continue;
        if (state.findUnitAt(nx, ny) != nullptr) continue;
        if (const City* city = state.findCityAt(nx, ny)) {
            if (city->ownerId != u->ownerId && city->hp > 0) continue;
        }
        actions.push_back({BotActionType::Move, u->id, nx, ny});
    }

    actions.push_back({BotActionType::Wait, u->id, u->x, u->y});
    return actions;
}

uint32_t findMostRelevantEnemyUnit(const SimState& state) {
    const Unit* focus = state.findUnitById(state.focusUnitId);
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
        const Unit* focus = state.findUnitById(state.focusUnitId);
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
    } else {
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
} // namespace

GameWorld::GameWorld(int32_t width, int32_t height, uint32_t seed, int32_t maxTurns, TurnMode mode, MapType mapType)
    : width_(width), height_(height), seed_(seed), maxTurns_(maxTurns), turnMode_(mode), mapType_(mapType), rng_(seed) {
    if (mapType_ == MapType::Random) {
        std::uniform_int_distribution<int> pick(1, 4);
        mapType_ = static_cast<MapType>(pick(rng_));
    }
    generateMap();
}

void GameWorld::generateMap() {
    tiles_.assign(static_cast<size_t>(width_ * height_), TerrainType::Grass);
    resources_.assign(static_cast<size_t>(width_ * height_), ResourceType::None);
    tileDevOwner_.assign(static_cast<size_t>(width_ * height_), 0);
    tileOwner_.assign(static_cast<size_t>(width_ * height_), 0);
    tileBuildings_.assign(static_cast<size_t>(width_ * height_), BuildingType::None);
    tileBuildingOwner_.assign(static_cast<size_t>(width_ * height_), 0);

    auto hash2d = [&](int32_t ix, int32_t iy, uint32_t salt) -> double {
        uint32_t h = static_cast<uint32_t>(ix) * 374761393u
                   + static_cast<uint32_t>(iy) * 668265263u
                   + seed_ * 1442695041u + salt * 2246822519u;
        h = (h ^ (h >> 13)) * 1274126177u;
        h = h ^ (h >> 16);
        return static_cast<double>(h & 0xFFFFu) / 65535.0;
    };

    auto smoothNoise = [&](double x, double y, uint32_t salt) -> double {
        int32_t x0 = static_cast<int32_t>(std::floor(x));
        int32_t y0 = static_cast<int32_t>(std::floor(y));
        double fx = x - x0;
        double fy = y - y0;
        double ux = fx * fx * (3.0 - 2.0 * fx);
        double uy = fy * fy * (3.0 - 2.0 * fy);
        double n00 = hash2d(x0, y0, salt);
        double n10 = hash2d(x0 + 1, y0, salt);
        double n01 = hash2d(x0, y0 + 1, salt);
        double n11 = hash2d(x0 + 1, y0 + 1, salt);
        double nx0 = n00 + (n10 - n00) * ux;
        double nx1 = n01 + (n11 - n01) * ux;
        return nx0 + (nx1 - nx0) * uy;
    };

    auto fbm = [&](double x, double y, uint32_t salt) -> double {
        return 0.65 * smoothNoise(x, y, salt) + 0.35 * smoothNoise(x * 2.1, y * 2.1, salt + 7u);
    };

    for (int32_t y = 0; y < height_; ++y) {
        for (int32_t x = 0; x < width_; ++x) {
            double nx = static_cast<double>(x) / std::max(1, width_ - 1);
            double ny = static_cast<double>(y) / std::max(1, height_ - 1);
            double dx = (nx - 0.5) * 2.0;
            double dy = (ny - 0.5) * 2.0;
            double centerDist = std::sqrt(dx * dx + dy * dy);

            double elev = fbm(x * 0.28, y * 0.28, 1u);
            double moist = fbm(x * 0.34, y * 0.34, 99u);

            if (mapType_ == MapType::Pangaea) {
                elev += 0.28 - centerDist * 0.38;
            } else if (mapType_ == MapType::Continents) {
                elev += 0.14 * std::sin(nx * 3.14159 * 2.0);
                if (x == 0 || y == 0 || x == width_ - 1 || y == height_ - 1) elev -= 0.18;
            } else if (mapType_ == MapType::Archipelago) {
                elev = fbm(x * 0.42, y * 0.42, 3u) - 0.08;
            } else if (mapType_ == MapType::Highlands) {
                elev += 0.22;
            }

            TerrainType t = TerrainType::Grass;
            if (elev < 0.34) {
                t = TerrainType::Water;
            } else if (elev > 0.78) {
                t = TerrainType::Mountain;
            } else if (elev > 0.66) {
                t = TerrainType::Hills;
            } else if (moist > 0.56) {
                t = TerrainType::Forest;
            } else if (moist < 0.42) {
                t = TerrainType::Plains;
            }
            tiles_[tileIndex(x, y)] = t;
            if (terrainMoveCost(t) > 0) {
                if (t == TerrainType::Forest && hash2d(x, y, 888u) <= 0.85) {
                    resources_[tileIndex(x, y)] = ResourceType::Wood;
                } else if ((t == TerrainType::Hills && hash2d(x, y, 555u) > 0.55) ||
                           hash2d(x, y, 777u) > 0.80) {
                    resources_[tileIndex(x, y)] = ResourceType::Iron;
                }
            }
        }
    }
}

bool GameWorld::allPositionsReachable(const std::vector<GridPos>& starts) const {
    if (starts.size() <= 1) return true;
    const size_t nTiles = static_cast<size_t>(width_ * height_);
    std::vector<bool> visited(nTiles, false);
    std::queue<GridPos> q;

    if (!isPassable(starts[0].x, starts[0].y)) return false;
    visited[static_cast<size_t>(tileIndex(starts[0].x, starts[0].y))] = true;
    q.push(starts[0]);

    while (!q.empty()) {
        GridPos cur = q.front();
        q.pop();
        for (int32_t dy = -1; dy <= 1; ++dy) {
            for (int32_t dx = -1; dx <= 1; ++dx) {
                if (dx == 0 && dy == 0) continue;
                int32_t nx = cur.x + dx;
                int32_t ny = cur.y + dy;
                if (!isPassable(nx, ny)) continue;
                size_t nIdx = static_cast<size_t>(tileIndex(nx, ny));
                if (!visited[nIdx]) {
                    visited[nIdx] = true;
                    q.push({nx, ny});
                }
            }
        }
    }

    for (size_t i = 1; i < starts.size(); ++i) {
        if (!isPassable(starts[i].x, starts[i].y)) return false;
        if (!visited[static_cast<size_t>(tileIndex(starts[i].x, starts[i].y))]) {
            return false;
        }
    }
    return true;
}

void GameWorld::carvePassableCorridor(GridPos from, GridPos to) {
    int32_t cx = from.x;
    int32_t cy = from.y;
    int32_t safety = (width_ + height_) * 4;
    while ((cx != to.x || cy != to.y) && safety-- > 0) {
        if (!isPassable(cx, cy)) {
            tiles_[tileIndex(cx, cy)] = TerrainType::Plains;
        }
        // Step one tile closer in x and/or y
        if (cx < to.x) ++cx;
        else if (cx > to.x) --cx;
        if (cy < to.y) ++cy;
        else if (cy > to.y) --cy;
    }
    if (!isPassable(to.x, to.y)) {
        tiles_[tileIndex(to.x, to.y)] = TerrainType::Plains;
    }
}

uint32_t GameWorld::addPlayer(const std::string& name, bool isBot, uint32_t token) {
    PlayerState p;
    p.id = static_cast<uint32_t>(players_.size() + 1);
    p.name = name;
    p.isBot = isBot;
    p.connected = isBot;
    p.sessionToken = token != 0 ? token : (seed_ * 31u + p.id * 9973u);
    p.fog.assign(static_cast<size_t>(width_ * height_), VisibilityState::Unexplored);
    players_.push_back(std::move(p));
    return players_.back().id;
}

void GameWorld::startGame() {
    if (started_ || players_.empty()) return;
    started_ = true;
    turn_ = 1;
    activePlayerId_ = players_.front().id;

    const size_t n = players_.size();
    std::vector<GridPos> starts(n);
    for (size_t i = 0; i < n; ++i) {
        double angle = (2.0 * 3.14159265358979 * static_cast<double>(i)) / static_cast<double>(n);
        int32_t cx = static_cast<int32_t>((width_ / 2.0) + (width_ * 0.30) * std::cos(angle));
        int32_t cy = static_cast<int32_t>((height_ / 2.0) + (height_ * 0.38) * std::sin(angle));
        starts[i] = {std::clamp(cx, 1, width_ - 2), std::clamp(cy, 1, height_ - 2)};
    }

    auto prepareStartingClusters = [&]() {
        for (size_t i = 0; i < n; ++i) {
            int32_t cx = starts[i].x;
            int32_t cy = starts[i].y;
            for (int32_t sy = -1; sy <= 1; ++sy) {
                for (int32_t sx = -1; sx <= 1; ++sx) {
                    int32_t px = std::clamp(cx + sx, 0, width_ - 1);
                    int32_t py = std::clamp(cy + sy, 0, height_ - 1);
                    if (terrainMoveCost(tiles_[tileIndex(px, py)]) <= 0) {
                        tiles_[tileIndex(px, py)] = TerrainType::Grass;
                    }
                }
            }
            tiles_[tileIndex(cx, cy)] = TerrainType::Grass;
            resources_[tileIndex(cx, cy)] = ResourceType::None;
            int32_t wx = std::clamp(cx + 1, 0, width_ - 1);
            tiles_[tileIndex(wx, cy)] = TerrainType::Plains;
            resources_[tileIndex(wx, cy)] = ResourceType::None;

            int32_t fx = std::clamp(cx - 1, 0, width_ - 1);
            int32_t fy = std::clamp(cy - 1, 0, height_ - 1);
            if ((fx != cx || fy != cy) && (fx != wx || fy != cy)) {
                tiles_[tileIndex(fx, fy)] = TerrainType::Forest;
                resources_[tileIndex(fx, fy)] = ResourceType::Wood;
            }
            int32_t ix = std::clamp(cx, 0, width_ - 1);
            int32_t iy = std::clamp(cy + 1, 0, height_ - 1);
            if ((ix != cx || iy != cy) && (ix != wx || iy != cy)) {
                tiles_[tileIndex(ix, iy)] = TerrainType::Hills;
                resources_[tileIndex(ix, iy)] = ResourceType::Iron;
            }
        }
    };

    // Ensure every player can reach every other player (no mountain traps or isolated islands)
    prepareStartingClusters();
    constexpr int kMaxRegenAttempts = 12;
    for (int attempt = 0; attempt < kMaxRegenAttempts && !allPositionsReachable(starts); ++attempt) {
        seed_ += 101u;
        generateMap();
        prepareStartingClusters();
    }
    if (!allPositionsReachable(starts)) {
        for (size_t i = 1; i < n; ++i) {
            carvePassableCorridor(starts[0], starts[i]);
        }
    }

    for (size_t i = 0; i < n; ++i) {
        int32_t cx = starts[i].x;
        int32_t cy = starts[i].y;
        int32_t wx = std::clamp(cx + 1, 0, width_ - 1);

        Unit settler = makeUnitStats(nextUnitId_++, players_[i].id, UnitType::Settler, cx, cy);
        units_[settler.id] = settler;

        Unit warrior = makeUnitStats(nextUnitId_++, players_[i].id, UnitType::Warrior, wx, cy);
        units_[warrior.id] = warrior;

        updateVisibility(players_[i].id);
    }
}

std::vector<AttackAnimEvent> GameWorld::takePendingAttackEvents() {
    std::vector<AttackAnimEvent> out;
    out.swap(pendingAttackEvents_);
    return out;
}

bool GameWorld::isTileVisibleTo(uint32_t playerId, int32_t x, int32_t y) const {
    if (x < 0 || x >= width_ || y < 0 || y >= height_) return false;
    const PlayerState* p = findPlayer(playerId);
    if (!p) return false;
    return p->fog[static_cast<size_t>(tileIndex(x, y))] == VisibilityState::Visible;
}

PlayerState* GameWorld::findPlayer(uint32_t id) {
    for (auto& p : players_) {
        if (p.id == id) return &p;
    }
    return nullptr;
}

const PlayerState* GameWorld::findPlayer(uint32_t id) const {
    for (const auto& p : players_) {
        if (p.id == id) return &p;
    }
    return nullptr;
}

int32_t GameWorld::chebyshevDist(int32_t x1, int32_t y1, int32_t x2, int32_t y2) {
    return std::max(std::abs(x1 - x2), std::abs(y1 - y2));
}

bool GameWorld::isPassable(int32_t x, int32_t y) const {
    if (x < 0 || x >= width_ || y < 0 || y >= height_) return false;
    return terrainMoveCost(tiles_[tileIndex(x, y)]) > 0;
}

int32_t GameWorld::moveCostAt(int32_t x, int32_t y) const {
    if (x < 0 || x >= width_ || y < 0 || y >= height_) return -1;
    return terrainMoveCost(tiles_[tileIndex(x, y)]);
}

Unit* GameWorld::findUnitAt(int32_t x, int32_t y) {
    for (auto& [id, u] : units_) {
        if (u.x == x && u.y == y) return &u;
    }
    return nullptr;
}

const Unit* GameWorld::findUnitAt(int32_t x, int32_t y) const {
    for (const auto& [id, u] : units_) {
        if (u.x == x && u.y == y) return &u;
    }
    return nullptr;
}

City* GameWorld::findCityAt(int32_t x, int32_t y) {
    for (auto& [id, c] : cities_) {
        if (c.x == x && c.y == y) return &c;
    }
    return nullptr;
}

const City* GameWorld::findCityAt(int32_t x, int32_t y) const {
    for (const auto& [id, c] : cities_) {
        if (c.x == x && c.y == y) return &c;
    }
    return nullptr;
}

int32_t GameWorld::cityBorderRadius(int32_t population) {
    return std::min(3, std::max(1, population));
}

void GameWorld::recomputeTileOwnership() {
    tileOwner_.assign(static_cast<size_t>(width_ * height_), 0);
    for (int32_t y = 0; y < height_; ++y) {
        for (int32_t x = 0; x < width_; ++x) {
            int32_t bestDist = std::numeric_limits<int32_t>::max();
            int32_t bestPop = -1;
            uint32_t bestOwner = 0;
            for (const auto& [cid, c] : cities_) {
                int32_t rad = cityBorderRadius(c.population);
                int32_t d = chebyshevDist(x, y, c.x, c.y);
                if (d <= rad) {
                    if (d < bestDist || (d == bestDist && c.population > bestPop)) {
                        bestDist = d;
                        bestPop = c.population;
                        bestOwner = c.ownerId;
                    }
                }
            }
            int32_t idx = tileIndex(x, y);
            tileOwner_[idx] = bestOwner;
            if (bestOwner != 0) {
                if (tileDevOwner_[idx] != 0) tileDevOwner_[idx] = bestOwner;
                if (tileBuildingOwner_[idx] != 0) tileBuildingOwner_[idx] = bestOwner;
            }
        }
    }
}

void GameWorld::updateVisibility(uint32_t playerId) {
    PlayerState* p = findPlayer(playerId);
    if (!p) return;

    for (auto& v : p->fog) {
        if (v == VisibilityState::Visible) {
            v = VisibilityState::Explored;
        }
    }

    auto revealAround = [&](int32_t cx, int32_t cy, int32_t radius) {
        for (int32_t dy = -radius; dy <= radius; ++dy) {
            for (int32_t dx = -radius; dx <= radius; ++dx) {
                int32_t nx = cx + dx;
                int32_t ny = cy + dy;
                if (nx >= 0 && nx < width_ && ny >= 0 && ny < height_) {
                    p->fog[tileIndex(nx, ny)] = VisibilityState::Visible;
                }
            }
        }
    };

    for (const auto& [id, u] : units_) {
        if (u.ownerId == playerId) {
            revealAround(u.x, u.y, SIGHT_RADIUS);
        }
    }
    for (const auto& [id, c] : cities_) {
        if (c.ownerId == playerId) {
            revealAround(c.x, c.y, SIGHT_RADIUS);
        }
    }
}

CommandResult GameWorld::moveUnit(uint32_t playerId, uint32_t unitId, int32_t tx, int32_t ty) {
    if (!started_ || gameOver_) return {false, "Game is not active", {}};
    if (turnMode_ == TurnMode::Sequential && activePlayerId_ != playerId) {
        return {false, "Not your turn", {}};
    }
    auto it = units_.find(unitId);
    if (it == units_.end()) return {false, "Unit not found", {}};
    Unit& u = it->second;
    if (u.ownerId != playerId) return {false, "You do not own this unit", {}};

    int32_t cost = moveCostAt(tx, ty);
    if (cost <= 0) return {false, "Target tile is impassable or out of bounds", {}};
    if (u.movesLeft < cost) {
        return {false,
                "Not enough movement points (need " + std::to_string(cost) +
                ", have " + std::to_string(u.movesLeft) + ")",
                {}};
    }

    int32_t dist = chebyshevDist(u.x, u.y, tx, ty);
    if (dist != 1) return {false, "Can only move 1 tile per move command", {}};

    if (Unit* blocker = findUnitAt(tx, ty)) {
        if (blocker->ownerId == playerId) {
            return {false, "Tile occupied by your own unit", {}};
        }
        return {false, "Tile occupied by enemy unit (use attack command)", {}};
    }

    if (City* city = findCityAt(tx, ty)) {
        if (city->ownerId != playerId && city->hp > 0) {
            return {false, "Enemy city still has " + std::to_string(city->hp) + " HP (attack to siege it)", {}};
        }
        if (city->ownerId != playerId && u.strength <= 0) {
            return {false, "Civilian units cannot capture enemy cities", {}};
        }
    }

    u.x = tx;
    u.y = ty;
    u.movesLeft -= cost;

    std::vector<std::string> events;
    if (City* city = findCityAt(tx, ty)) {
        if (city->ownerId != playerId && u.strength > 0 && city->hp <= 0) {
            uint32_t oldOwner = city->ownerId;
            city->ownerId = playerId;
            city->hp = CITY_MAX_HP / 2;
            std::ostringstream oss;
            oss << findPlayer(playerId)->name << " captured " << city->name << " from " << findPlayer(oldOwner)->name << "!";
            events.push_back(oss.str());
            recomputeTileOwnership();
            updateVisibility(oldOwner);
            checkVictoryConditions();
        }
    }

    updateVisibility(playerId);
    return {true, "Unit moved", std::move(events)};
}

CommandResult GameWorld::foundCity(uint32_t playerId, uint32_t unitId, const std::string& cityName) {
    if (!started_ || gameOver_) return {false, "Game is not active", {}};
    if (turnMode_ == TurnMode::Sequential && activePlayerId_ != playerId) {
        return {false, "Not your turn", {}};
    }
    auto it = units_.find(unitId);
    if (it == units_.end()) return {false, "Unit not found", {}};
    Unit u = it->second;
    if (u.ownerId != playerId) return {false, "You do not own this unit", {}};
    if (u.type != UnitType::Settler) return {false, "Only Settlers can found cities", {}};
    if (findCityAt(u.x, u.y) != nullptr) return {false, "A city already exists here", {}};

    for (const auto& [cid, c] : cities_) {
        if (chebyshevDist(c.x, c.y, u.x, u.y) <= 2) {
            return {false, "Too close to an existing city (min distance 3)", {}};
        }
    }

    City city;
    city.id = nextCityId_++;
    city.ownerId = playerId;
    city.name = cityName.empty() ? ("City_" + std::to_string(city.id)) : cityName;
    city.x = u.x;
    city.y = u.y;
    city.population = 1;
    city.producing = ProductionType::Warrior;
    city.hp = CITY_MAX_HP;
    cities_[city.id] = city;
    if (resources_[tileIndex(u.x, u.y)] != ResourceType::None) {
        tileDevOwner_[tileIndex(u.x, u.y)] = playerId;
    }

    units_.erase(it);
    recomputeTileOwnership();
    updateVisibility(playerId);

    std::ostringstream oss;
    oss << findPlayer(playerId)->name << " founded " << city.name << " at (" << city.x << "," << city.y << ").";
    return {true, "City founded", {oss.str()}};
}

CommandResult GameWorld::developTile(uint32_t playerId, uint32_t unitId) {
    if (!started_ || gameOver_) return {false, "Game is not active", {}};
    if (turnMode_ == TurnMode::Sequential && activePlayerId_ != playerId) {
        return {false, "Not your turn", {}};
    }
    auto it = units_.find(unitId);
    if (it == units_.end()) return {false, "Unit not found", {}};
    Unit& u = it->second;
    if (u.ownerId != playerId) return {false, "You do not own this unit", {}};
    if (u.type != UnitType::Builder) return {false, "Only Builders can build resource harvesters", {}};
    if (u.movesLeft <= 0) return {false, "No movement points left to develop tile", {}};
    if (u.buildsLeft <= 0) return {false, "Builder has no builds remaining", {}};

    int32_t idx = tileIndex(u.x, u.y);
    if (tileOwner_[idx] != playerId) {
        return {false, "Tile must be within your city borders to develop", {}};
    }
    ResourceType res = resources_[idx];
    if (res == ResourceType::None) {
        return {false, "No Wood or Iron resource on this tile", {}};
    }
    const PlayerState* owner = findPlayer(playerId);
    if (!owner) return {false, "Player not found", {}};
    if (res == ResourceType::Wood && !hasTechInMask(owner->techMask, TechId::Woodworking)) {
        return {false, "Requires Woodworking tech to harvest Wood", {}};
    }
    if (res == ResourceType::Iron && !hasTechInMask(owner->techMask, TechId::Mining)) {
        return {false, "Requires Mining tech to harvest Iron", {}};
    }
    if (tileDevOwner_[idx] == playerId) {
        return {false, "You have already developed this tile", {}};
    }

    int32_t bx = u.x;
    int32_t by = u.y;
    tileDevOwner_[idx] = playerId;
    u.movesLeft = 0;
    u.buildsLeft -= 1;

    bool expended = (u.buildsLeft <= 0);
    if (expended) {
        units_.erase(it);
        updateVisibility(playerId);
    }

    std::string impName = (res == ResourceType::Wood) ? "Lumber Camp (+2 Wood/turn)" : "Iron Mine (+2 Iron/turn)";
    std::ostringstream oss;
    oss << findPlayer(playerId)->name << " built a " << impName << " at (" << bx << "," << by << ")"
        << (expended ? " (Builder expended)." : ".");
    return {true, "Built " + impName, {oss.str()}};
}

CommandResult GameWorld::constructBuilding(uint32_t playerId, uint32_t unitId, BuildingType btype) {
    if (!started_ || gameOver_) return {false, "Game is not active", {}};
    if (turnMode_ == TurnMode::Sequential && activePlayerId_ != playerId) {
        return {false, "Not your turn", {}};
    }
    auto it = units_.find(unitId);
    if (it == units_.end()) return {false, "Unit not found", {}};
    Unit& u = it->second;
    if (u.ownerId != playerId) return {false, "You do not own this unit", {}};
    if (u.type != UnitType::Constructor) return {false, "Only Constructors can construct buildings", {}};
    if (u.movesLeft <= 0) return {false, "No movement points left to construct building", {}};
    if (u.buildsLeft <= 0) return {false, "Constructor has no builds remaining", {}};
    if (btype != BuildingType::Library && btype != BuildingType::Academy) {
        return {false, "Invalid building type", {}};
    }

    const PlayerState* owner = findPlayer(playerId);
    if (!owner) return {false, "Player not found", {}};
    if (btype == BuildingType::Academy && !hasTechInMask(owner->techMask, TechId::Scholarship)) {
        return {false, "Requires Scholarship tech to construct an Academy", {}};
    }

    int32_t idx = tileIndex(u.x, u.y);
    if (tileOwner_[idx] != playerId) {
        return {false, "Tile must be within your city borders to construct a building", {}};
    }
    if (findCityAt(u.x, u.y) != nullptr) {
        return {false, "Cannot construct a science building on a city center", {}};
    }
    if (tileBuildings_[idx] != BuildingType::None) {
        return {false, "This tile already has a building", {}};
    }

    int32_t bx = u.x;
    int32_t by = u.y;
    tileBuildings_[idx] = btype;
    tileBuildingOwner_[idx] = playerId;
    u.movesLeft = 0;
    u.buildsLeft -= 1;

    bool expended = (u.buildsLeft <= 0);
    if (expended) {
        units_.erase(it);
        updateVisibility(playerId);
    }

    std::string bDesc = std::string(buildingName(btype)) + " (+" + std::to_string(buildingScienceYield(btype)) + " Sci/turn)";
    std::ostringstream oss;
    oss << owner->name << " constructed a " << bDesc << " at (" << bx << "," << by << ")"
        << (expended ? " (Constructor expended)." : ".");
    return {true, "Constructed " + bDesc, {oss.str()}};
}

CommandResult GameWorld::selectTech(uint32_t playerId, TechId tech) {
    if (!started_ || gameOver_) return {false, "Game is not active", {}};
    PlayerState* p = findPlayer(playerId);
    if (!p) return {false, "Player not found", {}};
    if (hasTechInMask(p->techMask, tech) && tech != TechId::None) {
        return {false, std::string(techName(tech)) + " is already researched", {}};
    }
    if (!canResearchTech(p->techMask, tech)) {
        TechId req = techPrereq(tech);
        if (req != TechId::None) {
            return {false, std::string("Requires ") + techName(req) + " first", {}};
        }
        return {false, "Invalid technology selection", {}};
    }
    p->activeTech = tech;
    return {true, std::string("Now researching ") + techName(tech), {}};
}

CommandResult GameWorld::attackUnit(uint32_t playerId, uint32_t attackerId, int32_t tx, int32_t ty) {
    if (!started_ || gameOver_) return {false, "Game is not active", {}};
    if (turnMode_ == TurnMode::Sequential && activePlayerId_ != playerId) {
        return {false, "Not your turn", {}};
    }
    auto it = units_.find(attackerId);
    if (it == units_.end()) return {false, "Attacker not found", {}};
    Unit& att = it->second;
    if (att.ownerId != playerId) return {false, "You do not own this unit", {}};
    int32_t maxRange = unitAttackRange(att.type);
    if (maxRange <= 0 || att.strength <= 0) return {false, "Unit cannot attack", {}};
    if (att.movesLeft <= 0) return {false, "No movement points left", {}};

    int32_t dist = chebyshevDist(att.x, att.y, tx, ty);
    if (dist < 1 || dist > maxRange) {
        return {false, maxRange > 1 ? "Target out of range (max range 2)" : "Target must be adjacent", {}};
    }

    const int32_t fromX = att.x;
    const int32_t fromY = att.y;
    const UnitType attType = att.type;
    const TerrainType attTerrain = tiles_[tileIndex(fromX, fromY)];
    const TerrainType defTerrain = tiles_[tileIndex(tx, ty)];

    // 1. Check for an enemy unit on the target tile first
    Unit* def = findUnitAt(tx, ty);
    if (def && def->ownerId != playerId) {
        att.movesLeft = 0;
        CombatPreview cp = computeUnitCombat(att.type, def->type, attTerrain, defTerrain, dist);
        def->hp -= cp.attackerDeals;
        att.hp -= cp.defenderDeals;

        pendingAttackEvents_.push_back({
            attackerId, playerId, attType, fromX, fromY, tx, ty,
            (attType == UnitType::Archer || dist > 1), cp.attackerDeals
        });

        std::vector<std::string> events;
        std::ostringstream oss;
        oss << findPlayer(playerId)->name << "'s " << unitTypeName(attType)
            << (dist == 2 ? " fired at " : " attacked ")
            << findPlayer(def->ownerId)->name << " at (" << tx << "," << ty << ") dealing "
            << cp.attackerDeals << " dmg.";
        events.push_back(oss.str());

        uint32_t defOwner = def->ownerId;
        uint32_t defId = def->id;
        if (def->hp <= 0) {
            units_.erase(defId);
            events.push_back("Enemy unit destroyed!");
            if (att.hp > 0 && dist == 1) {
                City* city = findCityAt(tx, ty);
                if (!city || city->ownerId == playerId || city->hp <= 0) {
                    att.x = tx;
                    att.y = ty;
                    if (city && city->ownerId != playerId) {
                        city->ownerId = playerId;
                        city->hp = CITY_MAX_HP / 2;
                        recomputeTileOwnership();
                        events.push_back(findPlayer(playerId)->name + " captured " + city->name + "!");
                    }
                }
            }
        }
        if (att.hp <= 0) {
            units_.erase(attackerId);
            events.push_back("Attacking unit was lost in combat!");
        }

        updateVisibility(playerId);
        updateVisibility(defOwner);
        checkVictoryConditions();
        return {true, "Combat resolved", std::move(events)};
    }

    // 2. Otherwise check for an enemy city to siege
    City* city = findCityAt(tx, ty);
    if (city && city->ownerId != playerId) {
        att.movesLeft = 0;
        uint32_t oldOwner = city->ownerId;
        CombatPreview cp = computeCityCombat(att.type, city->population, attTerrain, defTerrain, dist);
        city->hp -= cp.attackerDeals;
        att.hp -= cp.defenderDeals;

        pendingAttackEvents_.push_back({
            attackerId, playerId, attType, fromX, fromY, tx, ty,
            (attType == UnitType::Archer || dist > 1), cp.attackerDeals
        });

        std::vector<std::string> events;
        std::ostringstream oss;
        oss << findPlayer(playerId)->name << "'s " << unitTypeName(attType)
            << " besieged " << city->name << " dealing " << cp.attackerDeals << " dmg.";
        events.push_back(oss.str());

        if (city->hp <= 0) {
            if (dist == 1 && att.hp > 0) {
                city->ownerId = playerId;
                city->hp = CITY_MAX_HP / 2;
                att.x = tx;
                att.y = ty;
                recomputeTileOwnership();
                events.push_back(findPlayer(playerId)->name + " captured " + city->name + "!");
            } else {
                city->hp = 0;
                events.push_back(city->name + "'s defenses fell! Move a melee unit in to capture.");
            }
        }
        if (att.hp <= 0) {
            units_.erase(attackerId);
            events.push_back("Attacking unit was lost in siege!");
        }

        updateVisibility(playerId);
        updateVisibility(oldOwner);
        checkVictoryConditions();
        return {true, "City siege resolved", std::move(events)};
    }

    return {false, "No enemy unit or city at target tile", {}};
}

CommandResult GameWorld::setProduction(uint32_t playerId, uint32_t cityId, ProductionType prod) {
    if (!started_ || gameOver_) return {false, "Game is not active", {}};
    auto it = cities_.find(cityId);
    if (it == cities_.end()) return {false, "City not found", {}};
    if (it->second.ownerId != playerId) return {false, "You do not own this city", {}};
    const PlayerState* owner = findPlayer(playerId);
    TechId req = productionRequiredTech(prod);
    if (req != TechId::None && (!owner || !hasTechInMask(owner->techMask, req))) {
        return {false, std::string("Requires ") + techName(req) + " tech", {}};
    }
    it->second.producing = prod;
    return {true, std::string("Production set to ") + productionName(prod), {}};
}

CommandResult GameWorld::endTurn(uint32_t playerId, bool& outTurnAdvanced) {
    outTurnAdvanced = false;
    if (!started_ || gameOver_) return {false, "Game is not active", {}};
    PlayerState* p = findPlayer(playerId);
    if (!p) return {false, "Player not found", {}};

    std::vector<std::string> events;
    if (turnMode_ == TurnMode::Sequential) {
        if (activePlayerId_ != playerId) return {false, "Not your turn", {}};
        p->endedTurn = true;
        size_t idx = 0;
        for (size_t i = 0; i < players_.size(); ++i) {
            if (players_[i].id == playerId) { idx = i; break; }
        }
        bool wrapped = false;
        for (size_t step = 1; step <= players_.size(); ++step) {
            size_t nextIdx = (idx + step) % players_.size();
            if (nextIdx <= idx) wrapped = true;
            if (players_[nextIdx].alive) {
                activePlayerId_ = players_[nextIdx].id;
                break;
            }
        }
        if (wrapped) {
            advanceFullTurn(events);
            outTurnAdvanced = true;
        }
    } else {
        p->endedTurn = true;
        bool allDone = true;
        for (const auto& pl : players_) {
            if (pl.alive && !pl.endedTurn) {
                allDone = false;
                break;
            }
        }
        if (allDone) {
            advanceFullTurn(events);
            outTurnAdvanced = true;
        }
    }

    return {true, "Turn ended", std::move(events)};
}

int32_t GameWorld::computeSciencePerTurn(uint32_t playerId) const {
    int32_t total = 0;
    for (const auto& [cid, c] : cities_) {
        if (c.ownerId == playerId) {
            total += 2 + c.population;
        }
    }
    for (int32_t i = 0; i < width_ * height_; ++i) {
        if (tileBuildingOwner_[i] == playerId) {
            total += buildingScienceYield(tileBuildings_[i]);
        }
    }
    return total;
}

TechId GameWorld::pickNextAvailableTech(const PlayerState& p) const {
    for (uint8_t t = 1; t <= TECH_COUNT; ++t) {
        TechId tid = static_cast<TechId>(t);
        if (canResearchTech(p.techMask, tid)) {
            return tid;
        }
    }
    return TechId::None;
}

void GameWorld::applyTechCompletion(PlayerState& owner, TechId tech, std::vector<std::string>& outEvents) {
    if (tech == TechId::None || hasTechInMask(owner.techMask, tech)) return;
    owner.techMask |= (1u << static_cast<uint8_t>(tech));
    outEvents.push_back(owner.name + " researched " + techName(tech) + " (" + techUnlockDesc(tech) + ")!");

    auto upgradeUnits = [&](UnitType fromType, UnitType toType) {
        int32_t count = 0;
        int32_t oldMax = unitMaxHp(fromType);
        int32_t newMax = unitMaxHp(toType);
        for (auto& [uid, u] : units_) {
            if (u.ownerId == owner.id && u.type == fromType) {
                u.type = toType;
                u.maxHp = newMax;
                u.hp = std::max<int32_t>(1, (u.hp * newMax) / std::max<int32_t>(1, oldMax));
                u.strength = unitBaseStrength(toType);
                u.maxMoves = unitMaxMoves(toType);
                u.movesLeft = std::min(u.maxMoves, u.movesLeft);
                ++count;
            }
        }
        if (count > 0) {
            outEvents.push_back(owner.name + "'s " + std::to_string(count) + " " +
                                unitTypeName(fromType) + "(s) upgraded to " + unitTypeName(toType) + "!");
        }
    };

    auto upgradeCityProduction = [&](ProductionType fromProd, ProductionType toProd) {
        for (auto& [cid, c] : cities_) {
            if (c.ownerId == owner.id && c.producing == fromProd) {
                c.producing = toProd;
            }
        }
    };

    if (tech == TechId::Swordsmanship) {
        upgradeUnits(UnitType::Warrior, UnitType::Swordsman);
        upgradeCityProduction(ProductionType::Warrior, ProductionType::Swordsman);
    } else if (tech == TechId::Fletching) {
        upgradeUnits(UnitType::Archer, UnitType::Crossbowman);
        upgradeCityProduction(ProductionType::Archer, ProductionType::Crossbowman);
    } else if (tech == TechId::BastionCraft) {
        upgradeUnits(UnitType::Defender, UnitType::Knight);
        upgradeCityProduction(ProductionType::Defender, ProductionType::Knight);
    }

    owner.activeTech = pickNextAvailableTech(owner);
}

void GameWorld::advanceFullTurn(std::vector<std::string>& outEvents) {
    turn_ += 1;
    for (auto& p : players_) {
        p.endedTurn = false;
    }

    for (auto& [id, u] : units_) {
        u.movesLeft = u.maxMoves;
        if (City* c = findCityAt(u.x, u.y)) {
            if (c->ownerId == u.ownerId && u.hp < u.maxHp) {
                u.hp = std::min(u.maxHp, u.hp + 15);
            }
        }
    }

    // Collect resources from developed Wood & Iron tiles and science buildings
    for (int32_t i = 0; i < width_ * height_; ++i) {
        uint32_t devOwner = tileDevOwner_[i];
        if (devOwner != 0) {
            PlayerState* owner = findPlayer(devOwner);
            if (owner && owner->alive) {
                if (resources_[i] == ResourceType::Wood) {
                    owner->wood += 2;
                    owner->gold += 1;
                } else if (resources_[i] == ResourceType::Iron) {
                    owner->iron += 2;
                    owner->gold += 1;
                }
            }
        }
        uint32_t bOwner = tileBuildingOwner_[i];
        if (bOwner != 0 && tileBuildings_[i] != BuildingType::None) {
            PlayerState* owner = findPlayer(bOwner);
            if (owner && owner->alive) {
                if (tileBuildings_[i] == BuildingType::Library) {
                    owner->gold += 1;
                } else if (tileBuildings_[i] == BuildingType::Academy) {
                    owner->culture += 1;
                }
            }
        }
    }

    // Advance science & tech research for each alive player
    for (auto& p : players_) {
        if (!p.alive) continue;
        int32_t sciGain = computeSciencePerTurn(p.id);
        p.science += sciGain;
        if (p.activeTech == TechId::None) {
            p.activeTech = pickNextAvailableTech(p);
        }
        if (p.activeTech != TechId::None && sciGain > 0) {
            size_t tIdx = static_cast<size_t>(p.activeTech);
            p.techProgress[tIdx] += sciGain;
            if (p.techProgress[tIdx] >= techCost(p.activeTech)) {
                p.techProgress[tIdx] = techCost(p.activeTech);
                applyTechCompletion(p, p.activeTech, outEvents);
            }
        }
    }

    for (auto& [cid, c] : cities_) {
        PlayerState* owner = findPlayer(c.ownerId);
        if (!owner) continue;

        if (c.hp < CITY_MAX_HP) {
            c.hp = std::min(CITY_MAX_HP, c.hp + 10);
        }

        c.food += 2 + c.population;
        c.production += 3 + c.population * 2;
        owner->gold += 3 + c.population;
        owner->culture += 1;

        if (c.food >= 10 * c.population) {
            c.food = 0;
            c.population += 1;
            outEvents.push_back(c.name + " grew to population " + std::to_string(c.population) + " (borders expanded!).");
        }

        ProductionCostSpec spec = productionSpec(c.producing, owner->buildersBuilt);
        if (c.production >= spec.prod) {
            if (owner->gold < spec.gold || owner->wood < spec.wood || owner->iron < spec.iron) {
                c.production = spec.prod;
                std::string missing;
                if (owner->gold < spec.gold) {
                    missing += std::to_string(spec.gold - owner->gold) + " Gold";
                }
                if (owner->wood < spec.wood) {
                    if (!missing.empty()) missing += ", ";
                    missing += std::to_string(spec.wood - owner->wood) + " Wood";
                }
                if (owner->iron < spec.iron) {
                    if (!missing.empty()) missing += ", ";
                    missing += std::to_string(spec.iron - owner->iron) + " Iron";
                }
                outEvents.push_back(c.name + " waiting on " + missing + " for " + std::string(productionName(c.producing)) + ".");
                continue;
            }
            if (c.producing == ProductionType::Monument) {
                owner->gold -= spec.gold;
                owner->wood -= spec.wood;
                owner->iron -= spec.iron;
                c.production -= spec.prod;
                owner->culture += 10;
                outEvents.push_back(c.name + " completed a Monument (+10 culture).");
                c.producing = ProductionType::Warrior;
            } else {
                int32_t sx = c.x;
                int32_t sy = c.y;
                bool hasSpawnSpot = (findUnitAt(sx, sy) == nullptr);
                if (!hasSpawnSpot) {
                    for (int32_t dy = -1; dy <= 1 && !hasSpawnSpot; ++dy) {
                        for (int32_t dx = -1; dx <= 1 && !hasSpawnSpot; ++dx) {
                            if (isPassable(c.x + dx, c.y + dy) && findUnitAt(c.x + dx, c.y + dy) == nullptr) {
                                sx = c.x + dx;
                                sy = c.y + dy;
                                hasSpawnSpot = true;
                            }
                        }
                    }
                }
                if (!hasSpawnSpot) {
                    c.production = spec.prod;
                    outEvents.push_back(c.name + " waiting for an open tile to spawn " + std::string(productionName(c.producing)) + ".");
                    continue;
                }
                owner->gold -= spec.gold;
                owner->wood -= spec.wood;
                owner->iron -= spec.iron;
                c.production -= spec.prod;
                if (hasSpawnSpot) {
                    UnitType spawnType = UnitType::Warrior;
                    if (c.producing == ProductionType::Settler) spawnType = UnitType::Settler;
                    else if (c.producing == ProductionType::Archer) spawnType = UnitType::Archer;
                    else if (c.producing == ProductionType::Crossbowman) spawnType = UnitType::Crossbowman;
                    else if (c.producing == ProductionType::Swordsman) spawnType = UnitType::Swordsman;
                    else if (c.producing == ProductionType::Defender) spawnType = UnitType::Defender;
                    else if (c.producing == ProductionType::Knight) spawnType = UnitType::Knight;
                    else if (c.producing == ProductionType::Constructor) spawnType = UnitType::Constructor;
                    else if (c.producing == ProductionType::Builder) {
                        spawnType = UnitType::Builder;
                        owner->buildersBuilt += 1;
                    }

                    Unit nu = makeUnitStats(nextUnitId_++, c.ownerId, spawnType, sx, sy);
                    units_[nu.id] = nu;
                    outEvents.push_back(c.name + " trained a " + productionName(c.producing) + ".");
                }
            }
        }
    }

    recomputeTileOwnership();

    for (auto& p : players_) {
        int32_t cityScore = 0;
        int32_t unitScore = 0;
        for (const auto& [cid, c] : cities_) {
            if (c.ownerId == p.id) cityScore += 10 + c.population * 5;
        }
        for (const auto& [uid, u] : units_) {
            if (u.ownerId == p.id) unitScore += 4;
        }
        p.score = cityScore + unitScore + p.science + p.culture;
        updateVisibility(p.id);
    }

    checkVictoryConditions();
}

void GameWorld::checkVictoryConditions() {
    if (gameOver_) return;

    int aliveCount = 0;
    uint32_t lastAlive = 0;
    for (auto& p : players_) {
        bool hasAssets = false;
        for (const auto& [cid, c] : cities_) {
            if (c.ownerId == p.id) { hasAssets = true; break; }
        }
        if (!hasAssets) {
            for (const auto& [uid, u] : units_) {
                if (u.ownerId == p.id) { hasAssets = true; break; }
            }
        }
        p.alive = hasAssets;
        if (p.alive) {
            ++aliveCount;
            lastAlive = p.id;
        }
    }

    if (players_.size() > 1 && aliveCount == 1) {
        gameOver_ = true;
        winnerId_ = lastAlive;
        gameOverReason_ = "Domination Victory";
        return;
    }

    if (turn_ > maxTurns_) {
        gameOver_ = true;
        int32_t bestScore = -1;
        for (const auto& p : players_) {
            if (p.score > bestScore) {
                bestScore = p.score;
                winnerId_ = p.id;
            }
        }
        gameOverReason_ = "Score Victory (Turn Limit)";
    }
}

std::vector<uint8_t> GameWorld::serializeSnapshotFor(uint32_t viewerPlayerId) const {
    const PlayerState* viewer = findPlayer(viewerPlayerId);
    PacketWriter w(MsgType::GameSnapshot);

    w.writeI32(turn_);
    w.writeU32(activePlayerId_);
    w.writeU8(static_cast<uint8_t>(turnMode_));
    w.writeBool(gameOver_);
    w.writeU32(winnerId_);
    w.writeString(gameOverReason_);
    w.writeI32(width_);
    w.writeI32(height_);

    for (int32_t i = 0; i < width_ * height_; ++i) {
        VisibilityState vis = viewer ? viewer->fog[i] : VisibilityState::Unexplored;
        w.writeU8(static_cast<uint8_t>(vis));
        if (vis == VisibilityState::Unexplored) {
            w.writeU8(0);
            w.writeU8(0);
            w.writeBool(false);
            w.writeU32(0);
            w.writeU8(0);
        } else {
            w.writeU8(static_cast<uint8_t>(tiles_[i]));
            w.writeU8(static_cast<uint8_t>(resources_[i]));
            w.writeBool(tileDevOwner_[i] != 0);
            w.writeU32(tileOwner_[i]);
            w.writeU8(static_cast<uint8_t>(tileBuildings_[i]));
        }
    }

    w.writeU16(static_cast<uint16_t>(players_.size()));
    for (const auto& p : players_) {
        w.writeU32(p.id);
        w.writeString(p.name);
        w.writeBool(p.isBot);
        w.writeBool(p.alive);
        w.writeBool(p.endedTurn);
        w.writeI32(p.score);
        w.writeI32(p.id == viewerPlayerId ? p.gold : 0);
        w.writeI32(p.id == viewerPlayerId ? p.wood : 0);
        w.writeI32(p.id == viewerPlayerId ? p.iron : 0);
        w.writeI32(p.id == viewerPlayerId ? p.science : 0);
        w.writeI32(p.id == viewerPlayerId ? p.culture : 0);
        w.writeI32(p.id == viewerPlayerId ? p.buildersBuilt : 0);
        w.writeU32(p.id == viewerPlayerId ? p.techMask : 0);
        w.writeU8(p.id == viewerPlayerId ? static_cast<uint8_t>(p.activeTech) : 0);
        int32_t actProg = (p.id == viewerPlayerId && p.activeTech != TechId::None)
            ? p.techProgress[static_cast<size_t>(p.activeTech)]
            : 0;
        w.writeI32(actProg);
        w.writeI32(p.id == viewerPlayerId ? computeSciencePerTurn(p.id) : 0);
    }

    std::vector<const Unit*> visibleUnits;
    for (const auto& [id, u] : units_) {
        bool isVisible = (u.ownerId == viewerPlayerId) ||
                         (viewer && viewer->fog[tileIndex(u.x, u.y)] == VisibilityState::Visible);
        if (isVisible) visibleUnits.push_back(&u);
    }
    w.writeU16(static_cast<uint16_t>(visibleUnits.size()));
    for (const Unit* u : visibleUnits) {
        w.writeU32(u->id);
        w.writeU32(u->ownerId);
        w.writeU8(static_cast<uint8_t>(u->type));
        w.writeI32(u->x);
        w.writeI32(u->y);
        w.writeI32(u->hp);
        w.writeI32(u->movesLeft);
        w.writeI32(u->buildsLeft);
    }

    std::vector<const City*> visibleCities;
    for (const auto& [id, c] : cities_) {
        bool isKnown = (c.ownerId == viewerPlayerId) ||
                       (viewer && viewer->fog[tileIndex(c.x, c.y)] != VisibilityState::Unexplored);
        if (isKnown) visibleCities.push_back(&c);
    }
    w.writeU16(static_cast<uint16_t>(visibleCities.size()));
    for (const City* c : visibleCities) {
        w.writeU32(c->id);
        w.writeU32(c->ownerId);
        w.writeString(c->name);
        w.writeI32(c->x);
        w.writeI32(c->y);
        w.writeI32(c->population);
        w.writeU8(c->ownerId == viewerPlayerId ? static_cast<uint8_t>(c->producing) : 0);
        w.writeI32(c->ownerId == viewerPlayerId ? c->production : 0);
        w.writeI32(c->hp);
    }

    return w.finalize();
}

bool GameWorld::isTileTraversableForBot(const PlayerState& bot, uint32_t movingUnitId,
                                        int32_t x, int32_t y,
                                        int32_t goalX, int32_t goalY,
                                        bool allowEnemyOnGoal) const {
    if (x < 0 || x >= width_ || y < 0 || y >= height_) return false;
    const int32_t idx = tileIndex(x, y);
    if (bot.fog[idx] != VisibilityState::Unexplored && terrainMoveCost(tiles_[idx]) <= 0) {
        return false;
    }

    if (const Unit* occ = findUnitAt(x, y)) {
        if (occ->id == movingUnitId) return true;
        if (occ->ownerId == bot.id) return false;
        if (bot.fog[idx] == VisibilityState::Visible) {
            return allowEnemyOnGoal && x == goalX && y == goalY;
        }
    }
    if (const City* city = findCityAt(x, y)) {
        if (city->ownerId != bot.id && city->hp > 0 && bot.fog[idx] != VisibilityState::Unexplored) {
            return allowEnemyOnGoal && x == goalX && y == goalY;
        }
    }
    return true;
}

std::vector<GridPos> GameWorld::findPathAStar(const PlayerState& bot, uint32_t movingUnitId,
                                              int32_t startX, int32_t startY,
                                              int32_t goalX, int32_t goalY,
                                              bool allowEnemyOnGoal) const {
    if (startX == goalX && startY == goalY) return {};

    const int32_t total = width_ * height_;
    const int32_t inf = std::numeric_limits<int32_t>::max();
    std::vector<int32_t> gScore(static_cast<size_t>(total), inf);
    std::vector<int32_t> parent(static_cast<size_t>(total), -1);
    std::vector<bool> closed(static_cast<size_t>(total), false);

    std::priority_queue<AStarNode, std::vector<AStarNode>, std::greater<AStarNode>> open;

    const int32_t startIdx = tileIndex(startX, startY);
    const int32_t goalIdx = tileIndex(goalX, goalY);
    gScore[startIdx] = 0;
    open.push({startX, startY, 0, chebyshevDist(startX, startY, goalX, goalY)});

    static constexpr int32_t kDirs[8][2] = {
        {0, -1}, {1, 0}, {0, 1}, {-1, 0},
        {-1, -1}, {1, -1}, {1, 1}, {-1, 1}
    };

    while (!open.empty()) {
        AStarNode cur = open.top();
        open.pop();

        const int32_t curIdx = tileIndex(cur.x, cur.y);
        if (closed[curIdx]) continue;
        closed[curIdx] = true;

        if (curIdx == goalIdx) {
            std::vector<GridPos> path;
            for (int32_t p = goalIdx; p != -1 && p != startIdx; p = parent[p]) {
                path.push_back({p % width_, p / width_});
            }
            std::reverse(path.begin(), path.end());
            return path;
        }

        for (const auto& d : kDirs) {
            int32_t nx = cur.x + d[0];
            int32_t ny = cur.y + d[1];
            if (!isTileTraversableForBot(bot, movingUnitId, nx, ny, goalX, goalY, allowEnemyOnGoal)) {
                continue;
            }
            const int32_t nIdx = tileIndex(nx, ny);
            if (closed[nIdx]) continue;

            int32_t stepCost = 1;
            if (bot.fog[nIdx] != VisibilityState::Unexplored) {
                int32_t mc = terrainMoveCost(tiles_[nIdx]);
                if (mc > 0) stepCost = mc;
            }

            int32_t tentativeG = cur.g + stepCost;
            if (tentativeG < gScore[nIdx]) {
                gScore[nIdx] = tentativeG;
                parent[nIdx] = curIdx;
                int32_t f = tentativeG + chebyshevDist(nx, ny, goalX, goalY);
                open.push({nx, ny, tentativeG, f});
            }
        }
    }
    return {};
}

bool GameWorld::chooseBotTarget(const PlayerState& bot, const Unit& unit,
                                int32_t& outGoalX, int32_t& outGoalY,
                                bool& outAllowEnemyOnGoal) const {
    outAllowEnemyOnGoal = false;

    if (unit.type == UnitType::Settler) {
        int32_t bestScore = std::numeric_limits<int32_t>::min();
        bool found = false;
        for (int32_t y = 0; y < height_; ++y) {
            for (int32_t x = 0; x < width_; ++x) {
                const int32_t idx = tileIndex(x, y);
                if (bot.fog[idx] != VisibilityState::Unexplored && terrainMoveCost(tiles_[idx]) <= 0) continue;
                if (!isTileTraversableForBot(bot, unit.id, x, y, x, y, false)) continue;

                bool tooClose = false;
                for (const auto& [cid, c] : cities_) {
                    if (c.ownerId != bot.id && bot.fog[tileIndex(c.x, c.y)] == VisibilityState::Unexplored) continue;
                    if (chebyshevDist(c.x, c.y, x, y) <= 2) {
                        tooClose = true;
                        break;
                    }
                }
                if (tooClose) continue;

                int32_t landAround = 0;
                for (int32_t dy = -1; dy <= 1; ++dy) {
                    for (int32_t dx = -1; dx <= 1; ++dx) {
                        int32_t ax = x + dx, ay = y + dy;
                        if (ax >= 0 && ax < width_ && ay >= 0 && ay < height_) {
                            int32_t aIdx = tileIndex(ax, ay);
                            if (bot.fog[aIdx] == VisibilityState::Unexplored || terrainMoveCost(tiles_[aIdx]) > 0) {
                                ++landAround;
                            }
                        }
                    }
                }

                int32_t threatPenalty = 0;
                for (const auto& [uid, other] : units_) {
                    if (other.ownerId != bot.id && other.strength > 0 &&
                        bot.fog[tileIndex(other.x, other.y)] == VisibilityState::Visible) {
                        int32_t d = chebyshevDist(other.x, other.y, x, y);
                        if (d <= 2) threatPenalty += (3 - d) * 40;
                    }
                }

                int32_t dist = chebyshevDist(unit.x, unit.y, x, y);
                int32_t score = landAround * 6 - dist * 18 - threatPenalty;
                if (score > bestScore) {
                    bestScore = score;
                    outGoalX = x;
                    outGoalY = y;
                    found = true;
                }
            }
        }
        return found;
    }

    if (unit.type == UnitType::Builder) {
        int32_t bestDist = std::numeric_limits<int32_t>::max();
        bool foundRes = false;
        for (int32_t y = 0; y < height_; ++y) {
            for (int32_t x = 0; x < width_; ++x) {
                int32_t idx = tileIndex(x, y);
                ResourceType r = resources_[idx];
                bool techOk = (r == ResourceType::Wood && hasTechInMask(bot.techMask, TechId::Woodworking)) ||
                              (r == ResourceType::Iron && hasTechInMask(bot.techMask, TechId::Mining));
                if (tileOwner_[idx] == bot.id && techOk && tileDevOwner_[idx] != bot.id) {
                    if (!isTileTraversableForBot(bot, unit.id, x, y, x, y, false)) continue;
                    int32_t d = chebyshevDist(unit.x, unit.y, x, y);
                    if (d < bestDist) {
                        bestDist = d;
                        outGoalX = x;
                        outGoalY = y;
                        foundRes = true;
                    }
                }
            }
        }
        if (foundRes) return true;
        for (const auto& [cid, c] : cities_) {
            if (c.ownerId == bot.id) {
                outGoalX = c.x;
                outGoalY = c.y;
                return true;
            }
        }
        return false;
    }

    if (unit.type == UnitType::Constructor) {
        int32_t bestDist = std::numeric_limits<int32_t>::max();
        bool foundSlot = false;
        for (int32_t y = 0; y < height_; ++y) {
            for (int32_t x = 0; x < width_; ++x) {
                int32_t idx = tileIndex(x, y);
                if (tileOwner_[idx] == bot.id && tileBuildings_[idx] == BuildingType::None &&
                    findCityAt(x, y) == nullptr && isPassable(x, y)) {
                    if (!isTileTraversableForBot(bot, unit.id, x, y, x, y, false)) continue;
                    int32_t d = chebyshevDist(unit.x, unit.y, x, y);
                    if (d < bestDist) {
                        bestDist = d;
                        outGoalX = x;
                        outGoalY = y;
                        foundSlot = true;
                    }
                }
            }
        }
        if (foundSlot) return true;
        for (const auto& [cid, c] : cities_) {
            if (c.ownerId == bot.id) {
                outGoalX = c.x;
                outGoalY = c.y;
                return true;
            }
        }
        return false;
    }

    if (unit.hp <= 35) {
        int32_t bestDist = std::numeric_limits<int32_t>::max();
        for (const auto& [cid, c] : cities_) {
            if (c.ownerId == bot.id) {
                int32_t d = chebyshevDist(unit.x, unit.y, c.x, c.y);
                if (d < bestDist) {
                    bestDist = d;
                    outGoalX = c.x;
                    outGoalY = c.y;
                }
            }
        }
        if (bestDist < std::numeric_limits<int32_t>::max()) return true;
    }

    for (const auto& [cid, c] : cities_) {
        if (c.ownerId != bot.id) continue;
        for (const auto& [uid, u] : units_) {
            if (u.ownerId != bot.id && bot.fog[tileIndex(u.x, u.y)] == VisibilityState::Visible) {
                if (chebyshevDist(c.x, c.y, u.x, u.y) <= 3) {
                    outGoalX = u.x;
                    outGoalY = u.y;
                    outAllowEnemyOnGoal = true;
                    return true;
                }
            }
        }
    }

    int32_t bestDist = std::numeric_limits<int32_t>::max();
    bool found = false;
    for (const auto& [cid, c] : cities_) {
        if (c.ownerId != bot.id && bot.fog[tileIndex(c.x, c.y)] != VisibilityState::Unexplored) {
            int32_t d = chebyshevDist(unit.x, unit.y, c.x, c.y);
            if (d < bestDist) {
                bestDist = d;
                outGoalX = c.x;
                outGoalY = c.y;
                outAllowEnemyOnGoal = true;
                found = true;
            }
        }
    }
    if (found) return true;

    for (const auto& [uid, u] : units_) {
        if (u.ownerId != bot.id && bot.fog[tileIndex(u.x, u.y)] == VisibilityState::Visible) {
            int32_t d = chebyshevDist(unit.x, unit.y, u.x, u.y);
            if (d < bestDist) {
                bestDist = d;
                outGoalX = u.x;
                outGoalY = u.y;
                outAllowEnemyOnGoal = true;
                found = true;
            }
        }
    }
    if (found) return true;

    for (int32_t y = 0; y < height_; ++y) {
        for (int32_t x = 0; x < width_; ++x) {
            if (bot.fog[tileIndex(x, y)] == VisibilityState::Unexplored) {
                int32_t d = chebyshevDist(unit.x, unit.y, x, y);
                if (d < bestDist) {
                    bestDist = d;
                    outGoalX = x;
                    outGoalY = y;
                    found = true;
                }
            }
        }
    }
    if (found) return true;

    outGoalX = width_ / 2;
    outGoalY = height_ / 2;
    return true;
}

ProductionType GameWorld::chooseCityProductionMinimax(const PlayerState& bot, const City& city) const {
    SimState base;
    base.width = width_;
    base.height = height_;
    base.turn = turn_;
    base.maxTurns = maxTurns_;
    base.botId = bot.id;
    base.tiles = tiles_;
    base.fog = bot.fog;

    for (const auto& [uid, u] : units_) {
        if (u.ownerId == bot.id || bot.fog[tileIndex(u.x, u.y)] == VisibilityState::Visible) {
            base.units.push_back(u);
        }
    }
    for (const auto& [cid, c] : cities_) {
        if (c.ownerId == bot.id || bot.fog[tileIndex(c.x, c.y)] != VisibilityState::Unexplored) {
            base.cities.push_back(c);
        }
    }

    int32_t myCities = 0;
    int32_t myMilitary = 0;
    int32_t mySettlers = 0;
    int32_t myBuilders = 0;
    int32_t myConstructors = 0;
    int32_t myArchers = 0;
    int32_t myDefenders = 0;
    for (const auto& c : base.cities) {
        if (c.ownerId == bot.id) ++myCities;
    }
    for (const auto& u : base.units) {
        if (u.ownerId == bot.id) {
            if (u.type == UnitType::Settler) ++mySettlers;
            else if (u.type == UnitType::Builder) ++myBuilders;
            else if (u.type == UnitType::Constructor) ++myConstructors;
            else {
                ++myMilitary;
                if (u.type == UnitType::Archer || u.type == UnitType::Crossbowman) ++myArchers;
                if (u.type == UnitType::Defender || u.type == UnitType::Knight) ++myDefenders;
            }
        }
    }
    int32_t undevelopedInBorders = 0;
    int32_t openBuildingSlots = 0;
    int32_t myScienceBuildings = 0;
    for (int32_t i = 0; i < width_ * height_; ++i) {
        if (tileOwner_[i] == bot.id) {
            ResourceType r = resources_[i];
            bool techOk = (r == ResourceType::Wood && hasTechInMask(bot.techMask, TechId::Woodworking)) ||
                          (r == ResourceType::Iron && hasTechInMask(bot.techMask, TechId::Mining));
            if (techOk && tileDevOwner_[i] != bot.id) {
                ++undevelopedInBorders;
            }
            int32_t bx = i % width_;
            int32_t by = i / width_;
            if (tileBuildings_[i] == BuildingType::None && findCityAt(bx, by) == nullptr && isPassable(bx, by)) {
                ++openBuildingSlots;
            }
        }
        if (tileBuildingOwner_[i] == bot.id && tileBuildings_[i] != BuildingType::None) {
            ++myScienceBuildings;
        }
    }

    bool canSettleSomewhere = false;
    for (int32_t y = 0; y < height_ && !canSettleSomewhere; ++y) {
        for (int32_t x = 0; x < width_ && !canSettleSomewhere; ++x) {
            if (base.canFoundCityAt(x, y)) canSettleSomewhere = true;
        }
    }

    bool enemyNear = false;
    for (const auto& u : base.units) {
        if (u.ownerId != bot.id && chebyshevDist(city.x, city.y, u.x, u.y) <= 4) {
            enemyNear = true;
            break;
        }
    }

    const int32_t prodPerTurn = 3 + city.population * 2;
    const int32_t turnsRemaining = std::max(0, maxTurns_ - turn_ + 1);

    ProductionType bestProd = ProductionType::Warrior;
    int32_t bestScore = std::numeric_limits<int32_t>::min();

    const ProductionType meleeProd = hasTechInMask(bot.techMask, TechId::Swordsmanship)
        ? ProductionType::Swordsman : ProductionType::Warrior;
    const ProductionType rangedProd = hasTechInMask(bot.techMask, TechId::Fletching)
        ? ProductionType::Crossbowman : ProductionType::Archer;
    const ProductionType guardProd = hasTechInMask(bot.techMask, TechId::BastionCraft)
        ? ProductionType::Knight : ProductionType::Defender;

    const ProductionType candidates[7] = {
        ProductionType::Builder,
        ProductionType::Constructor,
        meleeProd,
        rangedProd,
        guardProd,
        ProductionType::Settler,
        ProductionType::Monument
    };

    int32_t woodIncome = 0, ironIncome = 0;
    for (int32_t i = 0; i < width_ * height_; ++i) {
        if (tileDevOwner_[i] == bot.id) {
            if (resources_[i] == ResourceType::Wood) woodIncome += 2;
            else if (resources_[i] == ResourceType::Iron) ironIncome += 2;
        }
    }
    int32_t goldIncome = std::max<int32_t>(3, myCities * 4);

    for (ProductionType cand : candidates) {
        ProductionCostSpec spec = productionSpec(cand, bot.buildersBuilt);
        bool canAffordSoon = (bot.gold + goldIncome * 2 >= spec.gold) &&
                             (bot.wood + woodIncome * 2 >= spec.wood) &&
                             (bot.iron + ironIncome * 2 >= spec.iron);
        if (!canAffordSoon && cand != ProductionType::Warrior) continue;

        SimState sim = base;
        int32_t turnsToBuild = std::max(1, (spec.prod - city.production + prodPerTurn - 1) / prodPerTurn);
        int32_t strategicAdjust = 0;

        if (cand == ProductionType::Warrior || cand == ProductionType::Swordsman) {
            UnitType ut = (cand == ProductionType::Swordsman) ? UnitType::Swordsman : UnitType::Warrior;
            Unit nu = makeUnitStats(900001u, bot.id, ut, city.x, city.y);
            sim.units.push_back(nu);
            sim.focusUnitId = nu.id;
            if (enemyNear) strategicAdjust += 60;
            if (myMilitary == 0) strategicAdjust += 60;
        } else if (cand == ProductionType::Archer || cand == ProductionType::Crossbowman) {
            UnitType ut = (cand == ProductionType::Crossbowman) ? UnitType::Crossbowman : UnitType::Archer;
            Unit nu = makeUnitStats(900003u, bot.id, ut, city.x, city.y);
            sim.units.push_back(nu);
            sim.focusUnitId = nu.id;
            if (myArchers == 0 && myMilitary >= 1) strategicAdjust += 65;
            if (enemyNear) strategicAdjust += 45;
        } else if (cand == ProductionType::Defender || cand == ProductionType::Knight) {
            UnitType ut = (cand == ProductionType::Knight) ? UnitType::Knight : UnitType::Defender;
            Unit nu = makeUnitStats(900004u, bot.id, ut, city.x, city.y);
            sim.units.push_back(nu);
            sim.focusUnitId = nu.id;
            if (enemyNear && myDefenders == 0) strategicAdjust += 95;
            else if (myDefenders == 0) strategicAdjust += 35;
        } else if (cand == ProductionType::Constructor) {
            Unit nu = makeUnitStats(900006u, bot.id, UnitType::Constructor, city.x, city.y);
            sim.units.push_back(nu);
            sim.focusUnitId = nu.id;
            if (openBuildingSlots > 0 && myConstructors == 0 && myScienceBuildings < 2 && myMilitary >= 1 && !enemyNear) {
                strategicAdjust += 85;
            } else if (openBuildingSlots == 0 || myConstructors >= 1 || myScienceBuildings >= 3) {
                strategicAdjust -= 180;
            }
        } else if (cand == ProductionType::Settler) {
            Unit nu = makeUnitStats(900002u, bot.id, UnitType::Settler, city.x, city.y);
            sim.units.push_back(nu);
            sim.focusUnitId = nu.id;
            if (!canSettleSomewhere || mySettlers > 0 || myCities >= 3 || (turnsRemaining - turnsToBuild) < 4) {
                strategicAdjust -= 220;
            } else {
                strategicAdjust += 55;
            }
        } else if (cand == ProductionType::Builder) {
            Unit nu = makeUnitStats(900005u, bot.id, UnitType::Builder, city.x, city.y);
            sim.units.push_back(nu);
            sim.focusUnitId = nu.id;
            if (undevelopedInBorders > 0 && myBuilders == 0) strategicAdjust += 110;
            else if (undevelopedInBorders == 0 || myBuilders >= 2) strategicAdjust -= 180;
        } else {
            sim.bonusCulture += 10;
            if (turnsRemaining <= turnsToBuild + 1) strategicAdjust -= 120;
            else if (myCities >= 2 && myMilitary >= 2 && !enemyNear) strategicAdjust += 45;
        }

        int32_t val = minimaxAlphaBeta(sim, 1, std::numeric_limits<int32_t>::min(),
                                       std::numeric_limits<int32_t>::max(), false) + strategicAdjust;
        if (val > bestScore) {
            bestScore = val;
            bestProd = cand;
        }
    }

    return bestProd;
}

BotAction GameWorld::chooseUnitActionMinimax(const PlayerState& bot, const Unit& unit) const {
    SimState root;
    root.width = width_;
    root.height = height_;
    root.turn = turn_;
    root.maxTurns = maxTurns_;
    root.botId = bot.id;
    root.focusUnitId = unit.id;
    root.tiles = tiles_;
    root.fog = bot.fog;

    for (const auto& [uid, u] : units_) {
        if (u.ownerId == bot.id || bot.fog[tileIndex(u.x, u.y)] == VisibilityState::Visible) {
            root.units.push_back(u);
        }
    }
    for (const auto& [cid, c] : cities_) {
        if (c.ownerId == bot.id || bot.fog[tileIndex(c.x, c.y)] != VisibilityState::Unexplored) {
            root.cities.push_back(c);
        }
    }

    int32_t goalX = 0, goalY = 0;
    bool allowEnemy = false;
    bool hasTarget = chooseBotTarget(bot, unit, goalX, goalY, allowEnemy);

    bool hasAStarStep = false;
    GridPos aStarNext{};
    if (hasTarget) {
        root.hasObjective = true;
        root.objectiveX = goalX;
        root.objectiveY = goalY;
        auto path = findPathAStar(bot, unit.id, unit.x, unit.y, goalX, goalY, allowEnemy);
        if (!path.empty()) {
            aStarNext = path.front();
            hasAStarStep = true;
        }
    }

    auto actions = generateUnitActions(root, unit.id, false);
    BotAction bestAction{BotActionType::Wait, unit.id, unit.x, unit.y};
    int32_t bestVal = std::numeric_limits<int32_t>::min();
    int32_t alpha = std::numeric_limits<int32_t>::min();
    int32_t beta = std::numeric_limits<int32_t>::max();

    for (const auto& act : actions) {
        SimState next = root;
        applySimAction(next, act);
        int32_t val = minimaxAlphaBeta(next, MINIMAX_DEPTH - 1, alpha, beta, false);
        if (hasAStarStep && act.type == BotActionType::Move &&
            act.targetX == aStarNext.x && act.targetY == aStarNext.y) {
            val += 24;
        }
        if (val > bestVal) {
            bestVal = val;
            bestAction = act;
        }
        alpha = std::max(alpha, bestVal);
    }

    return bestAction;
}

std::vector<std::string> GameWorld::runBotTurn(uint32_t botPlayerId, bool& outTurnAdvanced) {
    std::vector<std::string> events;
    outTurnAdvanced = false;
    PlayerState* bot = findPlayer(botPlayerId);
    if (!bot || !bot->alive || gameOver_) return events;
    if (bot->activeTech == TechId::None) {
        TechId nextT = pickNextAvailableTech(*bot);
        if (nextT != TechId::None) bot->activeTech = nextT;
    }

    for (const auto& [cid, c] : cities_) {
        if (c.ownerId == botPlayerId) {
            ProductionType chosen = chooseCityProductionMinimax(*bot, c);
            setProduction(botPlayerId, cid, chosen);
        }
    }

    std::vector<uint32_t> myUnits;
    for (const auto& [id, u] : units_) {
        if (u.ownerId == botPlayerId) myUnits.push_back(id);
    }

    for (uint32_t uid : myUnits) {
        const int maxSteps = 4;
        for (int step = 0; step < maxSteps; ++step) {
            auto curIt = units_.find(uid);
            if (curIt == units_.end() || curIt->second.movesLeft <= 0) break;

            int32_t uIdx = tileIndex(curIt->second.x, curIt->second.y);
            if (curIt->second.type == UnitType::Builder && tileOwner_[uIdx] == botPlayerId && resources_[uIdx] != ResourceType::None && tileDevOwner_[uIdx] != botPlayerId) {
                auto devRes = developTile(botPlayerId, uid);
                events.insert(events.end(), devRes.broadcastEvents.begin(), devRes.broadcastEvents.end());
                if (devRes.ok) break;
            }
            if (curIt->second.type == UnitType::Constructor && tileOwner_[uIdx] == botPlayerId &&
                tileBuildings_[uIdx] == BuildingType::None && findCityAt(curIt->second.x, curIt->second.y) == nullptr) {
                BuildingType bt = hasTechInMask(bot->techMask, TechId::Scholarship)
                    ? BuildingType::Academy : BuildingType::Library;
                auto bRes = constructBuilding(botPlayerId, uid, bt);
                events.insert(events.end(), bRes.broadcastEvents.begin(), bRes.broadcastEvents.end());
                if (bRes.ok) break;
            }

            BotAction act = chooseUnitActionMinimax(*bot, curIt->second);
            if (act.type == BotActionType::Wait) break;

            CommandResult res;
            if (act.type == BotActionType::FoundCity) {
                res = foundCity(botPlayerId, uid, bot->name + "_City");
            } else if (act.type == BotActionType::Attack) {
                res = attackUnit(botPlayerId, uid, act.targetX, act.targetY);
            } else if (act.type == BotActionType::Move) {
                res = moveUnit(botPlayerId, uid, act.targetX, act.targetY);
            }

            events.insert(events.end(), res.broadcastEvents.begin(), res.broadcastEvents.end());
            if (!res.ok || act.type == BotActionType::FoundCity || act.type == BotActionType::Attack) {
                break;
            }
        }
    }

    auto endRes = endTurn(botPlayerId, outTurnAdvanced);
    events.insert(events.end(), endRes.broadcastEvents.begin(), endRes.broadcastEvents.end());
    return events;
}

} // namespace civnet