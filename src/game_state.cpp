#include "game_state.hpp"

#include <algorithm>
#include <cmath>
#include <limits>
#include <queue>
#include <sstream>

namespace civnet {

    namespace {
        constexpr int32_t SIGHT_RADIUS = 2;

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
            // Find the nearest known-passable (or unexplored) tile at least 3 tiles from any known city
            int32_t bestDist = INF;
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

        // Warrior priority 1: Nearest visible enemy unit
        int32_t bestDist = INF;
        bool found = false;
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

        // Warrior priority 2: Nearest known enemy city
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

        // Warrior priority 3: Nearest unexplored tile to scout the map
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

    std::vector<std::string> GameWorld::runBotTurn(uint32_t botPlayerId, bool& outTurnAdvanced) {
        std::vector<std::string> events;
        outTurnAdvanced = false;
        const PlayerState* bot = findPlayer(botPlayerId);
        if (!bot || !bot->alive || gameOver_) return events;

        // Gather bot's own unit IDs first (map may mutate if settler founds city)
        std::vector<uint32_t> myUnits;
        for (const auto& [id, u] : units_) {
            if (u.ownerId == botPlayerId) myUnits.push_back(id);
        }

        for (uint32_t uid : myUnits) {
            auto it = units_.find(uid);
            if (it == units_.end()) continue;
            int32_t maxSteps = it->second.maxMoves;

            for (int32_t step = 0; step < maxSteps; ++step) {
                auto cur = units_.find(uid);
                if (cur == units_.end() || cur->second.movesLeft <= 0) break;

                // Refresh bot pointer in case vectors/state were updated
                bot = findPlayer(botPlayerId);
                if (!bot || !bot->alive || gameOver_) break;

                if (cur->second.type == UnitType::Settler) {
                    auto res = foundCity(botPlayerId, uid, bot->name + "_City");
                    if (res.ok) {
                        events.insert(events.end(), res.broadcastEvents.begin(), res.broadcastEvents.end());
                        break;
                    }
                }

                int32_t cx = cur->second.x;
                int32_t cy = cur->second.y;

                // Attack adjacent visible enemy if Warrior
                bool acted = false;
                if (cur->second.type == UnitType::Warrior) {
                    for (int32_t dy = -1; dy <= 1 && !acted; ++dy) {
                        for (int32_t dx = -1; dx <= 1 && !acted; ++dx) {
                            if (dx == 0 && dy == 0) continue;
                            Unit* target = findUnitAt(cx + dx, cy + dy);
                            if (target && target->ownerId != botPlayerId &&
                                bot->fog[tileIndex(cx + dx, cy + dy)] == VisibilityState::Visible) {
                                auto res = attackUnit(botPlayerId, uid, cx + dx, cy + dy);
                                events.insert(events.end(), res.broadcastEvents.begin(), res.broadcastEvents.end());
                                acted = true;
                            }
                        }
                    }
                }
                if (acted) continue;

                // Compute A* path to best known target and take one step along it
                int32_t goalX = 0;
                int32_t goalY = 0;
                bool allowEnemyOnGoal = false;
                if (!chooseBotTarget(*bot, cur->second, goalX, goalY, allowEnemyOnGoal)) {
                    break;
                }

                std::vector<GridPos> path = findPathAStar(
                    *bot, uid, cx, cy, goalX, goalY, allowEnemyOnGoal);
                if (path.size() < 2) {
                    break;
                }

                const GridPos& next = path[1];
                auto res = moveUnit(botPlayerId, uid, next.x, next.y);
                if (res.ok) {
                    events.insert(events.end(), res.broadcastEvents.begin(), res.broadcastEvents.end());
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