#pragma once

#include "protocol.hpp"
#include <array>
#include <cstdint>
#include <map>
#include <random>
#include <string>
#include <vector>

namespace civnet {

enum class TurnMode : uint8_t {
    Sequential = 0,
    Simultaneous = 1
};

enum class MapType : uint8_t {
    Random = 0,
    Continents = 1,
    Pangaea = 2,
    Archipelago = 3,
    Highlands = 4
};

inline const char* mapTypeName(MapType m) {
    switch (m) {
        case MapType::Continents:  return "Continents";
        case MapType::Pangaea:     return "Pangaea";
        case MapType::Archipelago: return "Archipelago";
        case MapType::Highlands:   return "Highlands";
        default:                   return "Random";
    }
}

struct GridPos {
    int32_t x = 0;
    int32_t y = 0;
};

struct AttackAnimEvent {
    uint32_t attackerId = 0;
    uint32_t attackerOwnerId = 0;
    UnitType attackerType = UnitType::Warrior;
    int32_t fromX = 0;
    int32_t fromY = 0;
    int32_t toX = 0;
    int32_t toY = 0;
    bool isRanged = false;
    int32_t damageDealt = 0;
};

enum class BotActionType : uint8_t {
    Wait = 0,
    Move = 1,
    Attack = 2,
    FoundCity = 3,
    DevelopTile = 4,
    ConstructBuilding = 5
};

struct BotAction {
    BotActionType type = BotActionType::Wait;
    uint32_t unitId = 0;
    int32_t targetX = 0;
    int32_t targetY = 0;
    BuildingType buildingType = BuildingType::None;
};

struct Unit {
    uint32_t id = 0;
    uint32_t ownerId = 0;
    UnitType type = UnitType::Warrior;
    int32_t x = 0;
    int32_t y = 0;
    int32_t hp = 100;
    int32_t maxHp = 100;
    int32_t movesLeft = 2;
    int32_t maxMoves = 2;
    int32_t strength = 20;
    int32_t buildsLeft = 0;
};

struct City {
    uint32_t id = 0;
    uint32_t ownerId = 0;
    std::string name;
    int32_t x = 0;
    int32_t y = 0;
    int32_t population = 1;
    int32_t food = 0;
    int32_t production = 0;
    ProductionType producing = ProductionType::Warrior;
    int32_t hp = CITY_MAX_HP;
};

struct PlayerState {
    uint32_t id = 0;
    std::string name;
    bool isBot = false;
    bool connected = false;
    bool alive = true;
    bool endedTurn = false;
    uint32_t sessionToken = 0;
    int32_t gold = 15;
    int32_t wood = 5;
    int32_t iron = 0;
    int32_t science = 0;
    int32_t culture = 0;
    int32_t score = 0;
    int32_t buildersBuilt = 0;
    uint32_t techMask = 0;
    TechId activeTech = TechId::Woodworking;
    std::array<int32_t, TECH_COUNT + 1> techProgress{};
    std::vector<VisibilityState> fog;
};

struct CommandResult {
    bool ok = false;
    std::string message;
    std::vector<std::string> broadcastEvents;
};

class GameWorld {
public:
    GameWorld(int32_t width, int32_t height, uint32_t seed, int32_t maxTurns, TurnMode mode,
              MapType mapType = MapType::Random);

    uint32_t addPlayer(const std::string& name, bool isBot, uint32_t token = 0);
    void startGame();

    bool isStarted() const { return started_; }
    bool isGameOver() const { return gameOver_; }
    uint32_t winnerId() const { return winnerId_; }
    const std::string& gameOverReason() const { return gameOverReason_; }
    int32_t currentTurn() const { return turn_; }
    uint32_t activePlayerId() const { return activePlayerId_; }
    TurnMode turnMode() const { return turnMode_; }
    MapType resolvedMapType() const { return mapType_; }
    uint32_t seed() const { return seed_; }
    int32_t width() const { return width_; }
    int32_t height() const { return height_; }

    CommandResult moveUnit(uint32_t playerId, uint32_t unitId, int32_t tx, int32_t ty);
    CommandResult foundCity(uint32_t playerId, uint32_t unitId, const std::string& cityName);
    CommandResult developTile(uint32_t playerId, uint32_t unitId);
    CommandResult constructBuilding(uint32_t playerId, uint32_t unitId, BuildingType btype);
    CommandResult selectTech(uint32_t playerId, TechId tech);
    CommandResult attackUnit(uint32_t playerId, uint32_t attackerId, int32_t tx, int32_t ty);
    CommandResult setProduction(uint32_t playerId, uint32_t cityId, ProductionType prod);
    CommandResult endTurn(uint32_t playerId, bool& outTurnAdvanced);

    std::vector<uint8_t> serializeSnapshotFor(uint32_t viewerPlayerId) const;
    std::vector<std::string> runBotTurn(uint32_t botPlayerId, bool& outTurnAdvanced);

    // Drain attack animation events queued since the last call, and check Fog-of-War visibility
    std::vector<AttackAnimEvent> takePendingAttackEvents();
    bool isTileVisibleTo(uint32_t playerId, int32_t x, int32_t y) const;

    std::vector<PlayerState>& players() { return players_; }
    const std::vector<PlayerState>& players() const { return players_; }
    PlayerState* findPlayer(uint32_t id);
    const PlayerState* findPlayer(uint32_t id) const;

private:
    int32_t width_;
    int32_t height_;
    uint32_t seed_;
    int32_t maxTurns_;
    TurnMode turnMode_;
    MapType mapType_;

    bool started_ = false;
    bool gameOver_ = false;
    uint32_t winnerId_ = 0;
    std::string gameOverReason_;
    int32_t turn_ = 1;
    uint32_t activePlayerId_ = 0;

    uint32_t nextUnitId_ = 1;
    uint32_t nextCityId_ = 1;
    std::mt19937 rng_;

    std::vector<TerrainType> tiles_;
    std::vector<ResourceType> resources_;
    std::vector<uint32_t> tileDevOwner_;      // 0 = undeveloped, else playerId of developer
    std::vector<uint32_t> tileOwner_;         // 0 = neutral, else playerId of controlling city
    std::vector<BuildingType> tileBuildings_; // Science buildings placed by Constructors
    std::vector<uint32_t> tileBuildingOwner_; // 0 = none, else playerId of owner
    std::vector<PlayerState> players_;
    std::map<uint32_t, Unit> units_;
    std::map<uint32_t, City> cities_;
    std::vector<AttackAnimEvent> pendingAttackEvents_;

    void generateMap();
    bool allPositionsReachable(const std::vector<GridPos>& starts) const;
    void carvePassableCorridor(GridPos from, GridPos to);
    void updateVisibility(uint32_t playerId);
    void recomputeTileOwnership();
    static int32_t cityBorderRadius(int32_t population);
    int32_t computeSciencePerTurn(uint32_t playerId) const;
    void applyTechCompletion(PlayerState& owner, TechId tech, std::vector<std::string>& outEvents);
    TechId pickNextAvailableTech(const PlayerState& p) const;
    void advanceFullTurn(std::vector<std::string>& outEvents);
    void checkVictoryConditions();
    bool isPassable(int32_t x, int32_t y) const;
    int32_t moveCostAt(int32_t x, int32_t y) const;
    Unit* findUnitAt(int32_t x, int32_t y);
    const Unit* findUnitAt(int32_t x, int32_t y) const;
    City* findCityAt(int32_t x, int32_t y);
    const City* findCityAt(int32_t x, int32_t y) const;
    int32_t tileIndex(int32_t x, int32_t y) const { return y * width_ + x; }
    static int32_t chebyshevDist(int32_t x1, int32_t y1, int32_t x2, int32_t y2);

    bool isTileTraversableForBot(const PlayerState& bot, uint32_t movingUnitId,
                                 int32_t x, int32_t y,
                                 int32_t goalX, int32_t goalY,
                                 bool allowEnemyOnGoal) const;
    std::vector<GridPos> findPathAStar(const PlayerState& bot, uint32_t movingUnitId,
                                       int32_t startX, int32_t startY,
                                       int32_t goalX, int32_t goalY,
                                       bool allowEnemyOnGoal) const;
    bool chooseBotTarget(const PlayerState& bot, const Unit& unit,
                         int32_t& outGoalX, int32_t& outGoalY,
                         bool& outAllowEnemyOnGoal) const;
    ProductionType chooseCityProductionMinimax(const PlayerState& bot, const City& city) const;
    BotAction chooseUnitActionMinimax(const PlayerState& bot, const Unit& unit) const;
};

} // namespace civnet