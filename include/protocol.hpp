#pragma once

#include <arpa/inet.h>
#include <cstdint>
#include <cstring>
#include <stdexcept>
#include <string>
#include <vector>

namespace civnet {

constexpr uint32_t PROTOCOL_VERSION = 1;
constexpr uint32_t MAX_PACKET_SIZE = 4 * 1024 * 1024; // 4 MB safety cap

enum class MsgType : uint8_t {
    // Client -> Server
    JoinRequest    = 1,
    StartGame      = 2,
    MoveUnit       = 3,
    FoundCity      = 4,
    AttackUnit     = 5,
    SetProduction  = 6,
    EndTurn        = 7,
    Ping           = 8,
    DevelopTile    = 9,

    // Server -> Client
    JoinAccept     = 101,
    GameSnapshot   = 102,
    CommandResult  = 103,
    TurnStarted    = 104,
    EventLog       = 105,
    GameOver       = 106,
    Pong           = 107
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
    Settler  = 0,
    Warrior  = 1,
    Archer   = 2,
    Defender = 3,
    Builder  = 4
};

inline const char* unitTypeName(UnitType u) {
    switch (u) {
        case UnitType::Settler:  return "Settler";
        case UnitType::Warrior:  return "Warrior";
        case UnitType::Archer:   return "Archer";
        case UnitType::Defender: return "Defender";
        case UnitType::Builder:  return "Builder";
        default:                 return "Unit";
    }
}

inline int32_t unitAttackRange(UnitType u) {
    switch (u) {
        case UnitType::Archer:   return 2;
        case UnitType::Warrior:  return 1;
        case UnitType::Defender: return 1;
        default:                 return 0;
    }
}

enum class ProductionType : uint8_t {
    None     = 0,
    Warrior  = 1,
    Settler  = 2,
    Monument = 3,
    Archer   = 4,
    Defender = 5,
    Builder  = 6
};

struct ProductionCostSpec {
    int32_t prod = 0;
    int32_t gold = 0;
    int32_t wood = 0;
    int32_t iron = 0;
};

inline ProductionCostSpec productionSpec(ProductionType prod, int32_t buildersBuilt = 0) {
    switch (prod) {
        case ProductionType::Builder:  return {8 + buildersBuilt * 4, 3 + buildersBuilt * 2, 0, 0};
        case ProductionType::Warrior:  return {15,  5, 0, 0};
        case ProductionType::Archer:   return {18,  8, 5, 0};
        case ProductionType::Defender: return {20, 10, 0, 5};
        case ProductionType::Settler:  return {25, 15, 5, 0};
        case ProductionType::Monument: return {20, 10, 0, 0};
        default:                       return {9999, 0, 0, 0};
    }
}

inline int32_t productionCost(ProductionType prod, int32_t buildersBuilt = 0) {
    return productionSpec(prod, buildersBuilt).prod;
}

inline const char* productionName(ProductionType prod) {
    switch (prod) {
        case ProductionType::Builder:  return "Builder";
        case ProductionType::Warrior:  return "Warrior";
        case ProductionType::Settler:  return "Settler";
        case ProductionType::Monument: return "Monument";
        case ProductionType::Archer:   return "Archer";
        case ProductionType::Defender: return "Defender";
        default:                       return "None";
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
