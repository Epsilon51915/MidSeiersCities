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

        // Lightweight Fog-of-War-filtered world copy used by Minimax lookahead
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

            bool isKnownPassable(int32_t x, int32_t y) const {
                if (x < 0 || x >= width || y < 0 || y >= height) return false;
                const int32_t idx = tileIndex(x, y);
                return !(fog[idx] != VisibilityState::Unexplored && tiles[idx] == TerrainType::Water);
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
                    if (u.ownerId != botId && u.type == UnitType::Warrior) {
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
                state.cities.push_back(c);

                uint32_t removeId = actor->id;
                state.units.erase(
                    std::remove_if(state.units.begin(), state.units.end(),
                        [removeId](const Unit& u) { return u.id == removeId; }),
                    state.units.end());
                return;
            }

            if (action.type == BotActionType::Move) {
                if (!state.isKnownPassable(action.targetX, action.targetY)) return;
                if (state.findUnitAt(action.targetX, action.targetY) != nullptr) return;
                actor->x = action.targetX;
                actor->y = action.targetY;
                actor->movesLeft = std::max(0, actor->movesLeft - 1);

                if (City* city = state.findCityAt(actor->x, actor->y)) {
                    if (city->ownerId != actor->ownerId && actor->type == UnitType::Warrior) {
                        city->ownerId = actor->ownerId;
                    }
                }
                return;
            }

            if (action.type == BotActionType::Attack) {
                Unit* def = state.findUnitAt(action.targetX, action.targetY);
                if (!def || def->ownerId == actor->ownerId || actor->strength <= 0) return;

                actor->movesLeft = 0;
                int32_t attDmg = std::max(10, 30 + (actor->strength - def->strength));
                int32_t defDmg = (def->strength > 0) ? std::max(0, 20 + (def->strength - actor->strength) / 2) : 0;
                def->hp -= attDmg;
                actor->hp -= defDmg;

                uint32_t actorId = actor->id;
                uint32_t defId = def->id;
                bool defDied = (def->hp <= 0);
                bool actorDied = (actor->hp <= 0);

                if (defDied && !actorDied) {
                    actor->x = action.targetX;
                    actor->y = action.targetY;
                    if (City* city = state.findCityAt(actor->x, actor->y)) {
                        if (city->ownerId != actor->ownerId) {
                            city->ownerId = actor->ownerId;
                        }
                    }
                }

                state.units.erase(
                    std::remove_if(state.units.begin(), state.units.end(),
                        [actorId, defId, actorDied, defDied](const Unit& u) {
                            return (actorDied && u.id == actorId) || (defDied && u.id == defId);
                        }),
                    state.units.end());
            }
        }

        // Static evaluator for Minimax: combines combat (health after fight, damage to enemy),
        // unit distance to objective, city ownership/settlement value, and macro progress.
        int32_t evaluateSimState(const SimState& state) {
            int32_t score = state.bonusCulture * 12;

            for (const auto& c : state.cities) {
                int32_t cityVal = 260 + c.population * 35 + state.scoreSettlementSite(c.x, c.y);
                if (c.ownerId == state.botId) score += cityVal;
                else score -= cityVal;
            }

            for (const auto& u : state.units) {
                const bool isFriendly = (u.ownerId == state.botId);
                int32_t unitVal = (u.type == UnitType::Warrior ? 140 : 120) + u.hp * 2;

                // Reward healing wounded friendly units inside friendly cities
                if (isFriendly && u.hp < u.maxHp) {
                    if (const City* c = state.findCityAt(u.x, u.y); c && c->ownerId == state.botId) {
                        unitVal += 25;
                    }
                }

                // Penalize leaving a Settler adjacent to a visible enemy Warrior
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

            // Distance to current strategic objective for the focus unit
            if (state.hasObjective) {
                if (const Unit* focus = state.findUnitById(state.focusUnitId)) {
                    int32_t dist = SimState::chebyshev(focus->x, focus->y, state.objectiveX, state.objectiveY);
                    score -= dist * 16;

                    // Bonus for threatening an enemy city or being ready to engage
                    if (focus->type == UnitType::Warrior && dist <= 1) {
                        score += 18;
                    }
                }
            }

            // Penalize enemy Warriors parked right next to our cities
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
            const Unit* u = state.findUnitById(unitId);
            if (!u) {
                actions.push_back({ BotActionType::Wait, unitId, 0, 0 });
                return actions;
            }

            if (u->type == UnitType::Settler && state.canFoundCityAt(u->x, u->y)) {
                actions.push_back({ BotActionType::FoundCity, u->id, u->x, u->y });
            }

            // Attacks first for strong alpha-beta pruning
            if (u->type == UnitType::Warrior && u->strength > 0) {
                for (int32_t dy = -1; dy <= 1; ++dy) {
                    for (int32_t dx = -1; dx <= 1; ++dx) {
                        if (dx == 0 && dy == 0) continue;
                        int32_t nx = u->x + dx;
                        int32_t ny = u->y + dy;
                        if (const Unit* target = state.findUnitAt(nx, ny)) {
                            if (target->ownerId != u->ownerId) {
                                actions.push_back({ BotActionType::Attack, u->id, nx, ny });
                            }
                        }
                    }
                }
            }

            // Adjacent moves within move range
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

                // Use compact branching inside deeper plies to keep avg branching factor ~4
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
                    // No nearby enemy to contest this unit; skip straight to evaluator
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

        std::string productionName(ProductionType prod) {
            switch (prod) {
            case ProductionType::Warrior: return "Warrior";
            case ProductionType::Settler: return "Settler";
            case ProductionType::Monument: return "Monument";
            default: return "None";
            }
        }
    } // namespace

    GameWorld::GameWorld(int32_t width, int32_t height, uint32_t seed, int32_t maxTurns, TurnMode mode)
        : width_(width), height_(height), seed_(seed), maxTurns_(maxTurns), turnMode_(mode), rng_(seed) {
        generateMap();
    }

    void GameWorld::generateMap() {
        tiles_.assign(static_cast<size_t>(width_ * height_), TerrainType::Grass);
        std::uniform_int_distribution<int> dist(0, 99);

        for (int32_t y = 0; y < height_; ++y) {
            for (int32_t x = 0; x < width_; ++x) {
                // Keep borders mostly land, sprinkle water lakes & hills
                int roll = dist(rng_);
                TerrainType t = TerrainType::Grass;
                if (roll < 12 && x > 1 && x < width_ - 2 && y > 1 && y < height_ - 2) {
                    t = TerrainType::Water;
                }
                else if (roll < 32) {
                    t = TerrainType::Plains;
                }
                else if (roll < 50) {
                    t = TerrainType::Forest;
                }
                else if (roll < 64) {
                    t = TerrainType::Hills;
                }
                tiles_[tileIndex(x, y)] = t;
            }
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

        // Place starting Settler + Warrior for each player spread around the map
        const size_t n = players_.size();
        for (size_t i = 0; i < n; ++i) {
            double angle = (2.0 * 3.14159265358979 * static_cast<double>(i)) / static_cast<double>(n);
            int32_t cx = static_cast<int32_t>((width_ / 2.0) + (width_ * 0.30) * std::cos(angle));
            int32_t cy = static_cast<int32_t>((height_ / 2.0) + (height_ * 0.30) * std::sin(angle));
            cx = std::clamp(cx, 1, width_ - 2);
            cy = std::clamp(cy, 1, height_ - 2);

            // Ensure starting tiles are passable
            tiles_[tileIndex(cx, cy)] = TerrainType::Grass;
            int32_t wx = std::clamp(cx + 1, 0, width_ - 1);
            tiles_[tileIndex(wx, cy)] = TerrainType::Plains;

            Unit settler;
            settler.id = nextUnitId_++;
            settler.ownerId = players_[i].id;
            settler.type = UnitType::Settler;
            settler.x = cx;
            settler.y = cy;
            settler.hp = 100;
            settler.maxHp = 100;
            settler.movesLeft = 2;
            settler.maxMoves = 2;
            settler.strength = 0;
            units_[settler.id] = settler;

            Unit warrior;
            warrior.id = nextUnitId_++;
            warrior.ownerId = players_[i].id;
            warrior.type = UnitType::Warrior;
            warrior.x = wx;
            warrior.y = cy;
            warrior.hp = 100;
            warrior.maxHp = 100;
            warrior.movesLeft = 2;
            warrior.maxMoves = 2;
            warrior.strength = 25;
            units_[warrior.id] = warrior;

            updateVisibility(players_[i].id);
        }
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
        return tiles_[tileIndex(x, y)] != TerrainType::Water;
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

    void GameWorld::updateVisibility(uint32_t playerId) {
        PlayerState* p = findPlayer(playerId);
        if (!p) return;

        // Downgrade currently visible tiles to explored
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
        if (!started_ || gameOver_) return { false, "Game is not active", {} };
        if (turnMode_ == TurnMode::Sequential && activePlayerId_ != playerId) {
            return { false, "Not your turn", {} };
        }
        auto it = units_.find(unitId);
        if (it == units_.end()) return { false, "Unit not found", {} };
        Unit& u = it->second;
        if (u.ownerId != playerId) return { false, "You do not own this unit", {} };
        if (u.movesLeft <= 0) return { false, "No movement points left", {} };
        if (!isPassable(tx, ty)) return { false, "Target tile is impassable or out of bounds", {} };

        int32_t dist = chebyshevDist(u.x, u.y, tx, ty);
        if (dist != 1) return { false, "Can only move 1 tile per move command", {} };

        if (Unit* blocker = findUnitAt(tx, ty)) {
            if (blocker->ownerId == playerId) {
                return { false, "Tile occupied by your own unit", {} };
            }
            return { false, "Tile occupied by enemy unit (use attack command)", {} };
        }

        u.x = tx;
        u.y = ty;
        u.movesLeft -= 1;

        std::vector<std::string> events;
        // Check if capturing an undefended enemy city
        if (City* city = findCityAt(tx, ty)) {
            if (city->ownerId != playerId && u.type == UnitType::Warrior) {
                uint32_t oldOwner = city->ownerId;
                city->ownerId = playerId;
                std::ostringstream oss;
                oss << findPlayer(playerId)->name << " captured " << city->name << " from " << findPlayer(oldOwner)->name << "!";
                events.push_back(oss.str());
                updateVisibility(oldOwner);
                checkVictoryConditions();
            }
        }

        updateVisibility(playerId);
        return { true, "Unit moved", std::move(events) };
    }

    CommandResult GameWorld::foundCity(uint32_t playerId, uint32_t unitId, const std::string& cityName) {
        if (!started_ || gameOver_) return { false, "Game is not active", {} };
        if (turnMode_ == TurnMode::Sequential && activePlayerId_ != playerId) {
            return { false, "Not your turn", {} };
        }
        auto it = units_.find(unitId);
        if (it == units_.end()) return { false, "Unit not found", {} };
        Unit u = it->second;
        if (u.ownerId != playerId) return { false, "You do not own this unit", {} };
        if (u.type != UnitType::Settler) return { false, "Only Settlers can found cities", {} };
        if (findCityAt(u.x, u.y) != nullptr) return { false, "A city already exists here", {} };

        for (const auto& [cid, c] : cities_) {
            if (chebyshevDist(c.x, c.y, u.x, u.y) <= 2) {
                return { false, "Too close to an existing city (min distance 3)", {} };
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
        cities_[city.id] = city;

        units_.erase(it);
        updateVisibility(playerId);

        std::ostringstream oss;
        oss << findPlayer(playerId)->name << " founded " << city.name << " at (" << city.x << "," << city.y << ").";
        return { true, "City founded", {oss.str()} };
    }

    CommandResult GameWorld::attackUnit(uint32_t playerId, uint32_t attackerId, int32_t tx, int32_t ty) {
        if (!started_ || gameOver_) return { false, "Game is not active", {} };
        if (turnMode_ == TurnMode::Sequential && activePlayerId_ != playerId) {
            return { false, "Not your turn", {} };
        }
        auto it = units_.find(attackerId);
        if (it == units_.end()) return { false, "Attacker not found", {} };
        Unit& att = it->second;
        if (att.ownerId != playerId) return { false, "You do not own this unit", {} };
        if (att.type != UnitType::Warrior || att.strength <= 0) return { false, "Unit cannot attack", {} };
        if (att.movesLeft <= 0) return { false, "No movement points left", {} };
        if (chebyshevDist(att.x, att.y, tx, ty) != 1) return { false, "Target must be adjacent", {} };

        Unit* def = findUnitAt(tx, ty);
        if (!def || def->ownerId == playerId) return { false, "No enemy unit at target tile", {} };

        att.movesLeft = 0;
        int32_t attDmg = 30 + (att.strength - def->strength);
        int32_t defDmg = (def->strength > 0) ? (20 + (def->strength - att.strength) / 2) : 0;
        attDmg = std::max(10, attDmg);
        defDmg = std::max(0, defDmg);

        def->hp -= attDmg;
        att.hp -= defDmg;

        std::vector<std::string> events;
        std::ostringstream oss;
        oss << findPlayer(playerId)->name << "'s Warrior attacked " << findPlayer(def->ownerId)->name
            << " at (" << tx << "," << ty << ") dealing " << attDmg << " dmg.";
        events.push_back(oss.str());

        uint32_t defOwner = def->ownerId;
        uint32_t defId = def->id;
        if (def->hp <= 0) {
            units_.erase(defId);
            events.push_back("Enemy unit destroyed!");
            if (att.hp > 0) {
                att.x = tx;
                att.y = ty;
                if (City* city = findCityAt(tx, ty)) {
                    if (city->ownerId != playerId) {
                        city->ownerId = playerId;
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
        return { true, "Combat resolved", std::move(events) };
    }

    CommandResult GameWorld::setProduction(uint32_t playerId, uint32_t cityId, ProductionType prod) {
        if (!started_ || gameOver_) return { false, "Game is not active", {} };
        auto it = cities_.find(cityId);
        if (it == cities_.end()) return { false, "City not found", {} };
        if (it->second.ownerId != playerId) return { false, "You do not own this city", {} };
        it->second.producing = prod;
        return { true, "Production set to " + productionName(prod), {} };
    }

    CommandResult GameWorld::endTurn(uint32_t playerId, bool& outTurnAdvanced) {
        outTurnAdvanced = false;
        if (!started_ || gameOver_) return { false, "Game is not active", {} };
        PlayerState* p = findPlayer(playerId);
        if (!p) return { false, "Player not found", {} };

        std::vector<std::string> events;
        if (turnMode_ == TurnMode::Sequential) {
            if (activePlayerId_ != playerId) return { false, "Not your turn", {} };
            p->endedTurn = true;
            // Advance to next alive player, or advance full turn if wrapped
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
        }
        else {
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

        return { true, "Turn ended", std::move(events) };
    }

    void GameWorld::advanceFullTurn(std::vector<std::string>& outEvents) {
        turn_ += 1;
        for (auto& p : players_) {
            p.endedTurn = false;
        }

        // Reset unit moves & heal in friendly cities
        for (auto& [id, u] : units_) {
            u.movesLeft = u.maxMoves;
            if (City* c = findCityAt(u.x, u.y)) {
                if (c->ownerId == u.ownerId && u.hp < u.maxHp) {
                    u.hp = std::min(u.maxHp, u.hp + 15);
                }
            }
        }

        // Process city yields & production
        for (auto& [cid, c] : cities_) {
            PlayerState* owner = findPlayer(c.ownerId);
            if (!owner) continue;

            c.food += 2 + c.population;
            c.production += 3 + c.population * 2;
            owner->science += 2 + c.population;
            owner->culture += 1;

            if (c.food >= 10 * c.population) {
                c.food = 0;
                c.population += 1;
            }

            int32_t cost = productionCost(c.producing);
            if (c.production >= cost) {
                c.production -= cost;
                if (c.producing == ProductionType::Monument) {
                    owner->culture += 10;
                    outEvents.push_back(c.name + " completed a Monument (+10 culture).");
                    c.producing = ProductionType::Warrior;
                }
                else {
                    // Spawn unit on city tile or adjacent free passable tile
                    int32_t sx = c.x;
                    int32_t sy = c.y;
                    if (findUnitAt(sx, sy) != nullptr) {
                        bool foundSpot = false;
                        for (int32_t dy = -1; dy <= 1 && !foundSpot; ++dy) {
                            for (int32_t dx = -1; dx <= 1 && !foundSpot; ++dx) {
                                if (isPassable(c.x + dx, c.y + dy) && findUnitAt(c.x + dx, c.y + dy) == nullptr) {
                                    sx = c.x + dx;
                                    sy = c.y + dy;
                                    foundSpot = true;
                                }
                            }
                        }
                    }
                    if (findUnitAt(sx, sy) == nullptr) {
                        Unit nu;
                        nu.id = nextUnitId_++;
                        nu.ownerId = c.ownerId;
                        nu.type = (c.producing == ProductionType::Settler) ? UnitType::Settler : UnitType::Warrior;
                        nu.x = sx;
                        nu.y = sy;
                        nu.hp = 100;
                        nu.maxHp = 100;
                        nu.movesLeft = 2;
                        nu.maxMoves = 2;
                        nu.strength = (nu.type == UnitType::Warrior) ? 25 : 0;
                        units_[nu.id] = nu;
                        outEvents.push_back(c.name + " trained a " + productionName(c.producing) + ".");
                    }
                }
            }
        }

        // Recompute scores & visibility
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
        w.writeI32(width_);
        w.writeI32(height_);

        // Write Fog-of-War filtered tiles: Unexplored tiles do NOT leak terrain!
        for (int32_t i = 0; i < width_ * height_; ++i) {
            VisibilityState vis = viewer ? viewer->fog[i] : VisibilityState::Unexplored;
            w.writeU8(static_cast<uint8_t>(vis));
            if (vis == VisibilityState::Unexplored) {
                w.writeU8(0); // Masked terrain
            }
            else {
                w.writeU8(static_cast<uint8_t>(tiles_[i]));
            }
        }

        // Players summary
        w.writeU16(static_cast<uint16_t>(players_.size()));
        for (const auto& p : players_) {
            w.writeU32(p.id);
            w.writeString(p.name);
            w.writeBool(p.isBot);
            w.writeBool(p.alive);
            w.writeBool(p.endedTurn);
            w.writeI32(p.score);
            w.writeI32(p.id == viewerPlayerId ? p.science : 0);
            w.writeI32(p.id == viewerPlayerId ? p.culture : 0);
        }

        // Filter units strictly to those on Visible tiles (or owned by viewer)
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
        }

        // Filter cities strictly to Explored or Visible tiles (or owned by viewer)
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
        }

        return w.finalize();
    }

    bool GameWorld::isTileTraversableForBot(const PlayerState& bot, uint32_t movingUnitId,
        int32_t x, int32_t y,
        int32_t goalX, int32_t goalY,
        bool allowEnemyOnGoal) const {
        if (x < 0 || x >= width_ || y < 0 || y >= height_) return false;

        const int32_t idx = tileIndex(x, y);
        // Respect Fog of War: only avoid Water if the bot has explored this tile
        if (bot.fog[idx] != VisibilityState::Unexplored && tiles_[idx] == TerrainType::Water) {
            return false;
        }

        if (const Unit* blocker = findUnitAt(x, y)) {
            if (blocker->id == movingUnitId) return true;
            if (blocker->ownerId == bot.id) {
                return false; // Cannot stack onto friendly units
            }
            // Only treat enemy units as known obstacles when currently visible
            if (bot.fog[idx] == VisibilityState::Visible) {
                if (allowEnemyOnGoal && x == goalX && y == goalY) {
                    return true;
                }
                return false;
            }
        }

        return true;
    }

    std::vector<GridPos> GameWorld::findPathAStar(const PlayerState& bot, uint32_t movingUnitId,
        int32_t startX, int32_t startY,
        int32_t goalX, int32_t goalY,
        bool allowEnemyOnGoal) const {
        if (startX == goalX && startY == goalY) {
            return { {startX, startY} };
        }
        if (!isTileTraversableForBot(bot, movingUnitId, goalX, goalY, goalX, goalY, allowEnemyOnGoal)) {
            return {};
        }

        const size_t nTiles = static_cast<size_t>(width_ * height_);
        const int32_t INF = std::numeric_limits<int32_t>::max();
        std::vector<int32_t> gScore(nTiles, INF);
        std::vector<int32_t> parent(nTiles, -1);
        std::vector<bool> closed(nTiles, false);

        std::priority_queue<AStarNode, std::vector<AStarNode>, std::greater<AStarNode>> open;

        const int32_t startIdx = tileIndex(startX, startY);
        const int32_t goalIdx = tileIndex(goalX, goalY);
        gScore[startIdx] = 0;
        open.push({ startX, startY, 0, chebyshevDist(startX, startY, goalX, goalY) });

        while (!open.empty()) {
            AStarNode cur = open.top();
            open.pop();

            const int32_t curIdx = tileIndex(cur.x, cur.y);
            if (closed[curIdx]) continue;
            closed[curIdx] = true;

            if (curIdx == goalIdx) {
                std::vector<GridPos> path;
                for (int32_t idx = goalIdx; idx != -1; idx = parent[idx]) {
                    path.push_back({ idx % width_, idx / width_ });
                }
                std::reverse(path.begin(), path.end());
                return path;
            }

            // 8-directional neighbors matching GameWorld::moveUnit (Chebyshev distance 1)
            for (int32_t dy = -1; dy <= 1; ++dy) {
                for (int32_t dx = -1; dx <= 1; ++dx) {
                    if (dx == 0 && dy == 0) continue;
                    int32_t nx = cur.x + dx;
                    int32_t ny = cur.y + dy;
                    if (!isTileTraversableForBot(bot, movingUnitId, nx, ny, goalX, goalY, allowEnemyOnGoal)) {
                        continue;
                    }

                    const int32_t nextIdx = tileIndex(nx, ny);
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

    bool GameWorld::chooseBotTarget(const PlayerState& bot, const Unit& unit,
        int32_t& outGoalX, int32_t& outGoalY,
        bool& outAllowEnemyOnGoal) const {
        const int32_t INF = std::numeric_limits<int32_t>::max();
        outAllowEnemyOnGoal = false;

        if (unit.type == UnitType::Settler) {
            // Pick the best valid settlement site balancing tile quality, safety, and travel distance
            int32_t bestScore = std::numeric_limits<int32_t>::min();
            bool found = false;
            for (int32_t y = 0; y < height_; ++y) {
                for (int32_t x = 0; x < width_; ++x) {
                    const int32_t idx = tileIndex(x, y);
                    if (bot.fog[idx] != VisibilityState::Unexplored && tiles_[idx] == TerrainType::Water) {
                        continue;
                    }
                    if (!isTileTraversableForBot(bot, unit.id, x, y, x, y, false)) {
                        continue;
                    }
                    bool tooClose = false;
                    for (const auto& [cid, c] : cities_) {
                        bool knownCity = (c.ownerId == bot.id) ||
                            (bot.fog[tileIndex(c.x, c.y)] != VisibilityState::Unexplored);
                        if (knownCity && chebyshevDist(c.x, c.y, x, y) <= 2) {
                            tooClose = true;
                            break;
                        }
                    }
                    if (tooClose) continue;

                    int32_t landAround = 0;
                    for (int32_t dy = -1; dy <= 1; ++dy) {
                        for (int32_t dx = -1; dx <= 1; ++dx) {
                            int32_t nx = x + dx;
                            int32_t ny = y + dy;
                            if (nx >= 0 && nx < width_ && ny >= 0 && ny < height_) {
                                int32_t nidx = tileIndex(nx, ny);
                                if (bot.fog[nidx] == VisibilityState::Unexplored || tiles_[nidx] != TerrainType::Water) {
                                    ++landAround;
                                }
                            }
                        }
                    }
                    int32_t threatPenalty = 0;
                    for (const auto& [uid, other] : units_) {
                        if (other.ownerId != bot.id && other.type == UnitType::Warrior &&
                            bot.fog[tileIndex(other.x, other.y)] == VisibilityState::Visible) {
                            int32_t ed = chebyshevDist(other.x, other.y, x, y);
                            if (ed <= 2) threatPenalty += (3 - ed) * 40;
                        }
                    }

                    int32_t dist = chebyshevDist(unit.x, unit.y, x, y);
                    int32_t siteScore = landAround * 6 - dist * 18 - threatPenalty;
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

        // Wounded Warrior priority: retreat to nearest friendly city to heal if low HP
        if (unit.hp <= 35) {
            int32_t bestDist = INF;
            bool found = false;
            for (const auto& [cid, c] : cities_) {
                if (c.ownerId != bot.id) continue;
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

        // Warrior priority 1: Defend a friendly city threatened by a visible enemy within 3 tiles
        int32_t bestThreatDist = INF;
        bool found = false;
        for (const auto& [cid, c] : cities_) {
            if (c.ownerId != bot.id) continue;
            for (const auto& [uid, other] : units_) {
                if (other.ownerId == bot.id) continue;
                if (bot.fog[tileIndex(other.x, other.y)] != VisibilityState::Visible) continue;
                if (chebyshevDist(c.x, c.y, other.x, other.y) <= 3) {
                    int32_t d = chebyshevDist(unit.x, unit.y, other.x, other.y);
                    if (d < bestThreatDist) {
                        bestThreatDist = d;
                        outGoalX = other.x;
                        outGoalY = other.y;
                        outAllowEnemyOnGoal = true;
                        found = true;
                    }
                }
            }
        }
        if (found) return true;

        // Warrior priority 2: Capture an undefended known enemy city or assault nearest enemy city
        int32_t bestDist = INF;
        for (const auto& [cid, c] : cities_) {
            if (c.ownerId == bot.id) continue;
            if (bot.fog[tileIndex(c.x, c.y)] == VisibilityState::Unexplored) continue;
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
        for (const auto& [uid, other] : units_) {
            if (other.ownerId == bot.id) continue;
            if (bot.fog[tileIndex(other.x, other.y)] != VisibilityState::Visible) continue;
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
        for (int32_t y = 0; y < height_; ++y) {
            for (int32_t x = 0; x < width_; ++x) {
                if (bot.fog[tileIndex(x, y)] != VisibilityState::Unexplored) continue;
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

        // Fallback: march toward the center of the map
        outGoalX = width_ / 2;
        outGoalY = height_ / 2;
        return isTileTraversableForBot(bot, unit.id, outGoalX, outGoalY, outGoalX, outGoalY, false);
    }

    ProductionType GameWorld::chooseCityProductionMinimax(const PlayerState& bot, const City& city) const {
        // Build a Fog-of-War-filtered simulation state to compare Warrior, Settler, and Monument
        SimState base;
        base.width = width_;
        base.height = height_;
        base.turn = turn_;
        base.maxTurns = maxTurns_;
        base.botId = bot.id;
        base.tiles = tiles_;
        base.fog = bot.fog;

        int32_t myWarriors = 0;
        int32_t mySettlers = 0;
        int32_t visibleEnemies = 0;
        int32_t nearestEnemyToCity = std::numeric_limits<int32_t>::max();
        for (const auto& [id, u] : units_) {
            bool visible = (u.ownerId == bot.id) || (bot.fog[tileIndex(u.x, u.y)] == VisibilityState::Visible);
            if (!visible) continue;
            base.units.push_back(u);
            if (u.ownerId == bot.id) {
                if (u.type == UnitType::Warrior) ++myWarriors;
                else ++mySettlers;
            }
            else {
                ++visibleEnemies;
                nearestEnemyToCity = std::min(nearestEnemyToCity, chebyshevDist(city.x, city.y, u.x, u.y));
            }
        }

        int32_t myCities = 0;
        for (const auto& [cid, c] : cities_) {
            bool known = (c.ownerId == bot.id) || (bot.fog[tileIndex(c.x, c.y)] != VisibilityState::Unexplored);
            if (!known) continue;
            base.cities.push_back(c);
            if (c.ownerId == bot.id) ++myCities;
        }

        bool hasValidSettleSpot = false;
        for (int32_t y = 0; y < height_ && !hasValidSettleSpot; ++y) {
            for (int32_t x = 0; x < width_ && !hasValidSettleSpot; ++x) {
                if (base.canFoundCityAt(x, y)) hasValidSettleSpot = true;
            }
        }

        const int32_t prodPerTurn = 3 + city.population * 2;
        const int32_t turnsRemaining = std::max(1, maxTurns_ - turn_);
        const ProductionType candidates[3] = {
            ProductionType::Warrior,
            ProductionType::Settler,
            ProductionType::Monument
        };

        ProductionType bestProd = ProductionType::Warrior;
        int32_t bestScore = std::numeric_limits<int32_t>::min();

        for (ProductionType prod : candidates) {
            int32_t cost = productionCost(prod);
            int32_t remainingCost = std::max(1, cost - city.production);
            int32_t turnsToBuild = (remainingCost + prodPerTurn - 1) / prodPerTurn;

            // If it won't finish before turn limit, heavily penalize
            if (turnsToBuild > turnsRemaining) {
                int32_t score = -1000 - turnsToBuild * 10;
                if (score > bestScore) {
                    bestScore = score;
                    bestProd = prod;
                }
                continue;
            }

            SimState sim = base;
            int32_t strategicAdjust = -turnsToBuild * 15;

            if (prod == ProductionType::Warrior) {
                Unit spawned;
                spawned.id = 900001u;
                spawned.ownerId = bot.id;
                spawned.type = UnitType::Warrior;
                spawned.x = city.x;
                spawned.y = city.y;
                spawned.hp = 100;
                spawned.maxHp = 100;
                spawned.strength = 25;
                sim.units.push_back(spawned);
                sim.focusUnitId = spawned.id;

                // Boost military priority when threatened or outnumbered
                if (nearestEnemyToCity <= 4) strategicAdjust += 140;
                if (myWarriors <= visibleEnemies) strategicAdjust += 90;
                if (myWarriors < myCities + 1) strategicAdjust += 60;
            }
            else if (prod == ProductionType::Settler) {
                if (!hasValidSettleSpot || mySettlers >= 1 || myCities >= 3 || turnsRemaining - turnsToBuild < 4) {
                    strategicAdjust -= 320;
                }
                else {
                    Unit spawned;
                    spawned.id = 900002u;
                    spawned.ownerId = bot.id;
                    spawned.type = UnitType::Settler;
                    spawned.x = city.x;
                    spawned.y = city.y;
                    spawned.hp = 100;
                    spawned.maxHp = 100;
                    spawned.strength = 0;
                    sim.units.push_back(spawned);
                    sim.focusUnitId = spawned.id;
                    strategicAdjust += 135;
                    if (nearestEnemyToCity <= 3) strategicAdjust -= 180;
                }
            }
            else if (prod == ProductionType::Monument) {
                sim.bonusCulture += 10;
                // Monuments shine when safe with enough military and racing for score
                if (myWarriors >= std::max(2, visibleEnemies + 1) && nearestEnemyToCity > 4) {
                    strategicAdjust += 110;
                }
                if (turnsRemaining <= 6) {
                    strategicAdjust += 80;
                }
            }

            // Let the minimizing opponent take their best counter-move in the simulated state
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

        for (const auto& [id, u] : units_) {
            bool visible = (u.ownerId == bot.id) || (bot.fog[tileIndex(u.x, u.y)] == VisibilityState::Visible);
            if (visible) root.units.push_back(u);
        }
        for (const auto& [cid, c] : cities_) {
            bool known = (c.ownerId == bot.id) || (bot.fog[tileIndex(c.x, c.y)] != VisibilityState::Unexplored);
            if (known) root.cities.push_back(c);
        }

        int32_t goalX = 0;
        int32_t goalY = 0;
        bool allowEnemyOnGoal = false;
        root.hasObjective = chooseBotTarget(bot, unit, goalX, goalY, allowEnemyOnGoal);
        root.objectiveX = goalX;
        root.objectiveY = goalY;

        // Use A* to compute the obstacle-aware next step toward the prioritized objective
        bool hasAStarStep = false;
        GridPos aStarNext{ unit.x, unit.y };
        if (root.hasObjective) {
            auto path = findPathAStar(bot, unit.id, unit.x, unit.y, goalX, goalY, allowEnemyOnGoal);
            if (path.size() >= 2) {
                aStarNext = path[1];
                hasAStarStep = true;
            }
        }

        // Generate all legal actions for this unit at the root (full 8 directions + combat + settle)
        auto rootActions = generateUnitActions(root, unit.id, false);
        BotAction bestAction{ BotActionType::Wait, unit.id, unit.x, unit.y };
        int32_t bestScore = std::numeric_limits<int32_t>::min();
        int32_t alpha = std::numeric_limits<int32_t>::min();
        const int32_t beta = std::numeric_limits<int32_t>::max();

        for (const auto& act : rootActions) {
            SimState next = root;
            applySimAction(next, act);

            int32_t val = minimaxAlphaBeta(next, MINIMAX_DEPTH - 1, alpha, beta, false);

            // Guide Minimax along the A* shortest path around water/obstacles on ties or long marches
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

    std::vector<std::string> GameWorld::runBotTurn(uint32_t botPlayerId, bool& outTurnAdvanced) {
        std::vector<std::string> events;
        outTurnAdvanced = false;
        const PlayerState* bot = findPlayer(botPlayerId);
        if (!bot || !bot->alive || gameOver_) return events;

        // 1. Choose optimal production for each bot city via Minimax
        std::vector<uint32_t> myCities;
        for (const auto& [cid, c] : cities_) {
            if (c.ownerId == botPlayerId) myCities.push_back(cid);
        }
        for (uint32_t cid : myCities) {
            auto cit = cities_.find(cid);
            if (cit == cities_.end()) continue;
            ProductionType bestProd = chooseCityProductionMinimax(*bot, cit->second);
            if (bestProd != cit->second.producing) {
                setProduction(botPlayerId, cid, bestProd);
            }
        }

        // 2. Gather bot's own unit IDs first (map may mutate if settler founds city or unit dies)
        std::vector<uint32_t> myUnits;
        for (const auto& [id, u] : units_) {
            if (u.ownerId == botPlayerId) myUnits.push_back(id);
        }

        // 3. Decide every unit step via Minimax (with A* objective pathing)
        for (uint32_t uid : myUnits) {
            auto it = units_.find(uid);
            if (it == units_.end()) continue;
            int32_t maxSteps = it->second.maxMoves;

            for (int32_t step = 0; step < maxSteps; ++step) {
                auto cur = units_.find(uid);
                if (cur == units_.end() || cur->second.movesLeft <= 0) break;

                bot = findPlayer(botPlayerId);
                if (!bot || !bot->alive || gameOver_) break;

                BotAction action = chooseUnitActionMinimax(*bot, cur->second);
                if (action.type == BotActionType::Wait) {
                    break;
                }

                CommandResult res;
                if (action.type == BotActionType::FoundCity) {
                    res = foundCity(botPlayerId, uid, bot->name + "_City");
                }
                else if (action.type == BotActionType::Attack) {
                    res = attackUnit(botPlayerId, uid, action.targetX, action.targetY);
                }
                else if (action.type == BotActionType::Move) {
                    res = moveUnit(botPlayerId, uid, action.targetX, action.targetY);
                }

                if (res.ok) {
                    events.insert(events.end(), res.broadcastEvents.begin(), res.broadcastEvents.end());
                    if (action.type == BotActionType::FoundCity || action.type == BotActionType::Attack) {
                        break;
                    }
                }
                else {
                    break;
                }
            }
        }

        auto endRes = endTurn(botPlayerId, outTurnAdvanced);
        events.insert(events.end(), endRes.broadcastEvents.begin(), endRes.broadcastEvents.end());
        return events;
    }

} // namespace civnet