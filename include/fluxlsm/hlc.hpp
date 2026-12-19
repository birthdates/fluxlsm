#pragma once

#include <compare>
#include <cstdint>
#include <string>

namespace fluxlsm {

// Hybrid Logical Clock timestamp for causal ordering and LWW-CRDT tie-breaking.
struct HlcTimestamp {
    uint64_t physical_ms = 0;
    uint32_t logical = 0;
    uint32_t node_id = 0;

    auto operator<=>(const HlcTimestamp& other) const = default;
    bool operator==(const HlcTimestamp& other) const = default;

    std::string to_string() const;
    static HlcTimestamp parse(const std::string& s);
    bool is_zero() const { return physical_ms == 0 && logical == 0 && node_id == 0; }
};

class HybridLogicalClock {
public:
    explicit HybridLogicalClock(uint32_t node_id);

    // Advance clock for a local event.
    HlcTimestamp tick();

    // Advance clock upon receiving a remote timestamp.
    HlcTimestamp receive(const HlcTimestamp& remote);

    HlcTimestamp now() const { return current_; }
    uint32_t node_id() const { return node_id_; }

private:
    static uint64_t wall_clock_ms();

    uint32_t node_id_;
    HlcTimestamp current_{};
};

// Last-Write-Wins Element-Register CRDT value.
struct CrdtRecord {
    std::string key;
    std::string value;
    bool tombstone = false;
    HlcTimestamp ts{};

    // Returns true if `other` strictly supersedes `this` under LWW semantics.
    bool superseded_by(const CrdtRecord& other) const {
        return other.ts > ts;
    }

    size_t encoded_size() const {
        return sizeof(uint64_t) + sizeof(uint32_t) * 2 + 1 + sizeof(uint32_t) * 2 + key.size() + value.size();
    }
};

} // namespace fluxlsm
