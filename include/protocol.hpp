#pragma once

#include <algorithm>
#include <arpa/inet.h>
#include <cstdint>
#include <cstring>
#include <stdexcept>
#include <string>
#include <vector>

namespace civnet {

constexpr uint32_t PROTOCOL_VERSION = 1;
constexpr uint32_t MAX_PACKET_SIZE = 4 * 1024 * 1024; // 4 MB safety cap
constexpr int32_t CITY_MAX_HP = 100;
constexpr int32_t BUILDER_MAX_BUILDS = 2;
constexpr int32_t CONSTRUCTOR_MAX_BUILDS = 2;

enum class MsgType : uint8_t {
    // Client -> Server
    JoinRequest       = 1,
    StartGame         = 2,
    MoveUnit          = 3,
    FoundCity         = 4,
    AttackUnit        = 5,
    SetProduction     = 6,
    EndTurn           = 7,
    Ping              = 8,
    DevelopTile       = 9,
    SelectTech        = 10,
    ConstructBuilding = 11,

    // Server -> Client
    JoinAccept     = 101,
    GameSnapshot   = 102,
    CommandResult  = 103,
    TurnStarted    = 104,
    EventLog       = 105,
    GameOver       = 106,
    Pong           = 107,
    AttackEffect   = 108
};

enum class TerrainType : uint8_t {
    Grass    = 0,
    Plains   = 1,
    Forest   = 2,
    Hills    = 3,
    Water    = 4,
    Mountain = 5
};

enum class ResourceType : uint8_t {
    None = 0,
    Wood = 1,
    Iron = 2
};

inline const char* resourceName(ResourceType r) {
    switch (r) {
        case ResourceType::Wood: return "Wood";
        case ResourceType::Iron: return "Iron";
        default:                 return "None";
    }
}

enum class BuildingType : uint8_t {
    None    = 0,
    Library = 1,
    Academy = 2
};

inline const char* buildingName(BuildingType b) {
    switch (b) {
        case BuildingType::Library: return "Library";
        case BuildingType::Academy: return "Academy";
        default:                    return "None";
    }
}

inline int32_t buildingScienceYield(BuildingType b) {
    switch (b) {
        case BuildingType::Library: return 2;
        case BuildingType::Academy: return 4;
        default:                    return 0;
    }
}

enum class TechId : uint8_t {
    None          = 0,
    Woodworking   = 1, // Unlocks Wood harvesting (Lumber Camp)
    Mining        = 2, // Unlocks Iron harvesting (Iron Mine)
    Fletching     = 3, // Prereq: Woodworking. Upgrades Archers -> Crossbowmen
    Swordsmanship = 4, // Prereq: Mining. Upgrades Warriors -> Swordsmen
    Scholarship   = 5, // Prereq: Woodworking. Unlocks Academy (+4 Sci/turn)
    BastionCraft  = 6  // Prereq: Swordsmanship. Upgrades Defenders -> Knights
};

constexpr size_t TECH_COUNT = 6; // TechId 1..6

inline const char* techName(TechId t) {
    switch (t) {
        case TechId::Woodworking:   return "Woodworking";
        case TechId::Mining:        return "Mining";
        case TechId::Fletching:     return "Fletching";
        case TechId::Swordsmanship: return "Swordsmanship";
        case TechId::Scholarship:   return "Scholarship";
        case TechId::BastionCraft:  return "Bastion Craft";
        default:                    return "None";
    }
}

inline int32_t techCost(TechId t) {
    switch (t) {
        case TechId::Woodworking:   return 12;
        case TechId::Mining:        return 15;
        case TechId::Fletching:     return 22;
        case TechId::Swordsmanship: return 22;
        case TechId::Scholarship:   return 25;
        case TechId::BastionCraft:  return 28;
        default:                    return 0;
    }
}

inline TechId techPrereq(TechId t) {
    switch (t) {
        case TechId::Fletching:     return TechId::Woodworking;
        case TechId::Scholarship:   return TechId::Woodworking;
        case TechId::Swordsmanship: return TechId::Mining;
        case TechId::BastionCraft:  return TechId::Swordsmanship;
        default:                    return TechId::None;
    }
}

inline const char* techUnlockDesc(TechId t) {
    switch (t) {
        case TechId::Woodworking:   return "Unlocks Wood harvesting (Lumber Camp)";
        case TechId::Mining:        return "Unlocks Iron harvesting (Iron Mine)";
        case TechId::Fletching:     return "Upgrades Archers -> Crossbowmen";
        case TechId::Swordsmanship: return "Upgrades Warriors -> Swordsmen";
        case TechId::Scholarship:   return "Unlocks Academy (+4 Sci/turn)";
        case TechId::BastionCraft:  return "Upgrades Defenders -> Knights";
        default:                    return "";
    }
}

inline bool hasTechInMask(uint32_t mask, TechId t) {
    if (t == TechId::None) return true;
    return (mask & (1u << static_cast<uint8_t>(t))) != 0;
}

inline bool canResearchTech(uint32_t mask, TechId t) {
    if (t == TechId::None || static_cast<uint8_t>(t) > TECH_COUNT) return false;
    if (hasTechInMask(mask, t)) return false;
    return hasTechInMask(mask, techPrereq(t));
}

inline int32_t terrainMoveCost(TerrainType t) {
    switch (t) {
        case TerrainType::Grass:    return 1;
        case TerrainType::Plains:   return 1;
        case TerrainType::Forest:   return 2;
        case TerrainType::Hills:    return 2;
        case TerrainType::Water:    return -1;
        case TerrainType::Mountain: return -1;
        default:                    return -1;
    }
}

inline bool isRoughTerrain(TerrainType t) {
    return t == TerrainType::Forest || t == TerrainType::Hills;
}

inline const char* terrainName(TerrainType t) {
    switch (t) {
        case TerrainType::Grass:    return "Grassland";
        case TerrainType::Plains:   return "Plains";
        case TerrainType::Forest:   return "Forest";
        case TerrainType::Hills:    return "Hills";
        case TerrainType::Water:    return "Water";
        case TerrainType::Mountain: return "Mountain";
        default:                    return "Unknown";
    }
}

enum class UnitType : uint8_t {
    Settler     = 0,
    Warrior     = 1,
    Archer      = 2,
    Defender    = 3,
    Builder     = 4,
    Constructor = 5,
    Swordsman   = 6,
    Crossbowman = 7,
    Knight      = 8
};

inline const char* unitTypeName(UnitType u) {
    switch (u) {
        case UnitType::Settler:     return "Settler";
        case UnitType::Warrior:     return "Warrior";
        case UnitType::Archer:      return "Archer";
        case UnitType::Defender:    return "Defender";
        case UnitType::Builder:     return "Builder";
        case UnitType::Constructor: return "Constructor";
        case UnitType::Swordsman:   return "Swordsman";
        case UnitType::Crossbowman: return "Crossbowman";
        case UnitType::Knight:      return "Knight";
        default:                    return "Unit";
    }
}

inline int32_t unitAttackRange(UnitType u) {
    switch (u) {
        case UnitType::Archer:      return 2;
        case UnitType::Crossbowman: return 2;
        case UnitType::Warrior:     return 1;
        case UnitType::Swordsman:   return 1;
        case UnitType::Defender:    return 1;
        case UnitType::Knight:      return 1;
        default:                    return 0;
    }
}

inline int32_t unitBaseStrength(UnitType u) {
    switch (u) {
        case UnitType::Warrior:     return 25;
        case UnitType::Swordsman:   return 35;
        case UnitType::Archer:      return 22;
        case UnitType::Crossbowman: return 32;
        case UnitType::Defender:    return 18;
        case UnitType::Knight:      return 28;
        default:                    return 0;
    }
}

inline int32_t unitMaxHp(UnitType u) {
    switch (u) {
        case UnitType::Archer:      return 80;
        case UnitType::Crossbowman: return 100;
        case UnitType::Swordsman:   return 120;
        case UnitType::Defender:    return 140;
        case UnitType::Knight:      return 160;
        case UnitType::Builder:     return 60;
        case UnitType::Constructor: return 60;
        default:                    return 100;
    }
}

inline int32_t unitMaxMoves(UnitType u) {
    switch (u) {
        case UnitType::Knight: return 3;
        default:               return 2;
    }
}

inline int32_t effectiveDefenseStrength(UnitType defType) {
    int32_t bonus = 0;
    if (defType == UnitType::Defender) bonus = 12;
    else if (defType == UnitType::Knight) bonus = 14;
    return unitBaseStrength(defType) + bonus;
}

struct CombatPreview {
    int32_t attackerDeals = 0;
    int32_t defenderDeals = 0;
    int32_t terrainMod = 0; // +6 from Forest/Hills, -6 into Forest/Hills, 0 if neutral or ranged
};

inline CombatPreview computeUnitCombat(UnitType attType, UnitType defType,
                                       TerrainType attTerrain, TerrainType defTerrain,
                                       int32_t dist) {
    CombatPreview out{};
    int32_t attStr = unitBaseStrength(attType);
    int32_t defBaseStr = unitBaseStrength(defType);
    int32_t defStr = effectiveDefenseStrength(defType);

    if (dist == 1) {
        if (isRoughTerrain(attTerrain)) out.terrainMod += 6;
        if (isRoughTerrain(defTerrain)) out.terrainMod -= 6;
    }

    int32_t effAtt = attStr + out.terrainMod;
    out.attackerDeals = std::max<int32_t>(10, 30 + (effAtt - defStr));
    out.defenderDeals = (dist == 1 && defBaseStr > 0)
        ? std::max<int32_t>(0, 20 + (defStr - effAtt) / 2)
        : 0;
    return out;
}

inline CombatPreview computeCityCombat(UnitType attType, int32_t cityPop,
                                       TerrainType attTerrain, TerrainType cityTerrain,
                                       int32_t dist) {
    CombatPreview out{};
    int32_t attStr = unitBaseStrength(attType);
    int32_t cityDef = 18 + cityPop * 2;

    if (dist == 1) {
        if (isRoughTerrain(attTerrain)) out.terrainMod += 6;
        if (isRoughTerrain(cityTerrain)) out.terrainMod -= 6;
    }

    int32_t effAtt = attStr + out.terrainMod;
    out.attackerDeals = std::max<int32_t>(10, 30 + (effAtt - cityDef));
    out.defenderDeals = (dist == 1) ? std::max<int32_t>(5, 16 + (cityDef - effAtt) / 2) : 0;
    return out;
}

enum class ProductionType : uint8_t {
    None        = 0,
    Warrior     = 1,
    Settler     = 2,
    Monument    = 3,
    Archer      = 4,
    Defender    = 5,
    Builder     = 6,
    Constructor = 7,
    Swordsman   = 8,
    Crossbowman = 9,
    Knight      = 10
};

struct ProductionCostSpec {
    int32_t prod = 0;
    int32_t gold = 0;
    int32_t wood = 0;
    int32_t iron = 0;
};

inline ProductionCostSpec productionSpec(ProductionType prod, int32_t buildersBuilt = 0) {
    switch (prod) {
        case ProductionType::Builder:     return {8 + buildersBuilt * 4, 3 + buildersBuilt * 2, 0, 0};
        case ProductionType::Constructor: return {12, 6, 2, 0};
        case ProductionType::Warrior:     return {15,  5, 0, 0};
        case ProductionType::Swordsman:   return {18,  8, 0, 5};
        case ProductionType::Archer:      return {18,  8, 5, 0};
        case ProductionType::Crossbowman: return {22, 10, 6, 2};
        case ProductionType::Defender:    return {20, 10, 0, 5};
        case ProductionType::Knight:      return {26, 14, 0, 8};
        case ProductionType::Settler:     return {25, 15, 5, 0};
        case ProductionType::Monument:    return {20, 10, 0, 0};
        default:                          return {9999, 0, 0, 0};
    }
}

inline int32_t productionCost(ProductionType prod, int32_t buildersBuilt = 0) {
    return productionSpec(prod, buildersBuilt).prod;
}

inline const char* productionName(ProductionType prod) {
    switch (prod) {
        case ProductionType::Builder:     return "Builder";
        case ProductionType::Constructor: return "Constructor";
        case ProductionType::Warrior:     return "Warrior";
        case ProductionType::Swordsman:   return "Swordsman";
        case ProductionType::Settler:     return "Settler";
        case ProductionType::Monument:    return "Monument";
        case ProductionType::Archer:      return "Archer";
        case ProductionType::Crossbowman: return "Crossbowman";
        case ProductionType::Defender:    return "Defender";
        case ProductionType::Knight:      return "Knight";
        default:                          return "None";
    }
}

inline TechId productionRequiredTech(ProductionType prod) {
    switch (prod) {
        case ProductionType::Swordsman:   return TechId::Swordsmanship;
        case ProductionType::Crossbowman: return TechId::Fletching;
        case ProductionType::Knight:      return TechId::BastionCraft;
        default:                          return TechId::None;
    }
}

enum class VisibilityState : uint8_t {
    Unexplored = 0,
    Explored   = 1,
    Visible    = 2
};

class PacketWriter {
public:
    explicit PacketWriter(MsgType type) {
        buf_.resize(5);
        buf_[4] = static_cast<uint8_t>(type);
    }

    void writeU8(uint8_t v) { buf_.push_back(v); }

    void writeU16(uint16_t v) {
        uint16_t n = htons(v);
        appendBytes(&n, sizeof(n));
    }

    void writeI32(int32_t v) {
        uint32_t n = htonl(static_cast<uint32_t>(v));
        appendBytes(&n, sizeof(n));
    }

    void writeU32(uint32_t v) {
        uint32_t n = htonl(v);
        appendBytes(&n, sizeof(n));
    }

    void writeBool(bool v) { writeU8(v ? 1 : 0); }

    void writeString(const std::string& s) {
        if (s.size() > 65535) {
            throw std::runtime_error("String too large for packet");
        }
        writeU16(static_cast<uint16_t>(s.size()));
        if (!s.empty()) {
            appendBytes(s.data(), s.size());
        }
    }

    std::vector<uint8_t> finalize() {
        uint32_t payloadLen = static_cast<uint32_t>(buf_.size() - 4);
        uint32_t netLen = htonl(payloadLen);
        std::memcpy(buf_.data(), &netLen, sizeof(netLen));
        return std::move(buf_);
    }

private:
    void appendBytes(const void* data, size_t len) {
        const auto* p = static_cast<const uint8_t*>(data);
        buf_.insert(buf_.end(), p, p + len);
    }

    std::vector<uint8_t> buf_;
};

class PacketReader {
public:
    PacketReader(const uint8_t* data, size_t len) : data_(data), len_(len) {}

    uint8_t readU8() {
        ensure(1);
        return data_[pos_++];
    }

    uint16_t readU16() {
        ensure(2);
        uint16_t n;
        std::memcpy(&n, data_ + pos_, 2);
        pos_ += 2;
        return ntohs(n);
    }

    int32_t readI32() {
        return static_cast<int32_t>(readU32());
    }

    uint32_t readU32() {
        ensure(4);
        uint32_t n;
        std::memcpy(&n, data_ + pos_, 4);
        pos_ += 4;
        return ntohl(n);
    }

    bool readBool() { return readU8() != 0; }

    std::string readString() {
        uint16_t slen = readU16();
        ensure(slen);
        std::string s(reinterpret_cast<const char*>(data_ + pos_), slen);
        pos_ += slen;
        return s;
    }

    size_t remaining() const { return len_ - pos_; }

private:
    void ensure(size_t n) const {
        if (pos_ + n > len_) {
            throw std::runtime_error("Packet truncated");
        }
    }

    const uint8_t* data_;
    size_t len_;
    size_t pos_ = 0;
};

} // namespace civnet