#pragma once

#include "protocol.hpp"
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
        int32_t hp = 100;
    };

    struct PlayerState {
        uint32_t id = 0;
        std::string name;
        bool isBot = false;
        bool connected = false;
        bool alive = true;
        bool endedTurn = false;
        uint32_t sessionToken = 0;
        int32_t science = 0;
        int32_t culture = 0;
        int32_t score = 0;
        // Per-tile visibility state (size = width * height)
        std::vector<VisibilityState> fog;
    };

    struct CommandResult {
        bool ok = false;
        std::string message;
        std::vector<std::string> broadcastEvents;
    };

    class GameWorld {
    public:
        GameWorld(int32_t width, int32_t height, uint32_t seed, int32_t maxTurns, TurnMode mode);

        uint32_t addPlayer(const std::string& name, bool isBot, uint32_t token = 0);
        void startGame();

        bool isStarted() const { return started_; }
        bool isGameOver() const { return gameOver_; }
        uint32_t winnerId() const { return winnerId_; }
        const std::string& gameOverReason() const { return gameOverReason_; }
        int32_t currentTurn() const { return turn_; }
        uint32_t activePlayerId() const { return activePlayerId_; }
        TurnMode turnMode() const { return turnMode_; }
        int32_t width() const { return width_; }
        int32_t height() const { return height_; }

        // Server-validated commands
        CommandResult moveUnit(uint32_t playerId, uint32_t unitId, int32_t tx, int32_t ty);
        CommandResult foundCity(uint32_t playerId, uint32_t unitId, const std::string& cityName);
        CommandResult attackUnit(uint32_t playerId, uint32_t attackerId, int32_t tx, int32_t ty);
        CommandResult setProduction(uint32_t playerId, uint32_t cityId, ProductionType prod);
        CommandResult endTurn(uint32_t playerId, bool& outTurnAdvanced);

        // Build a Fog-of-War filtered snapshot strictly for viewerPlayerId
        std::vector<uint8_t> serializeSnapshotFor(uint32_t viewerPlayerId) const;

        // In-process AI bot decision maker (uses only viewer's visible info)
        std::vector<std::string> runBotTurn(uint32_t botPlayerId, bool& outTurnAdvanced);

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
        std::vector<PlayerState> players_;
        // Ordered std::map (never unordered_map) for deterministic iteration
        std::map<uint32_t, Unit> units_;
        std::map<uint32_t, City> cities_;

        void generateMap();
        void updateVisibility(uint32_t playerId);
        void advanceFullTurn(std::vector<std::string>& outEvents);
        void checkVictoryConditions();
        bool isPassable(int32_t x, int32_t y) const;
        Unit* findUnitAt(int32_t x, int32_t y);
        const Unit* findUnitAt(int32_t x, int32_t y) const;
        City* findCityAt(int32_t x, int32_t y);
        const City* findCityAt(int32_t x, int32_t y) const;
        int32_t tileIndex(int32_t x, int32_t y) const { return y * width_ + x; }
        static int32_t chebyshevDist(int32_t x1, int32_t y1, int32_t x2, int32_t y2);

        // Fog-of-War-aware A* pathfinding and Minimax decision-making for AI bots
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