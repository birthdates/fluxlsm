#include "fluxlsm/hlc.hpp"

#include <algorithm>
#include <chrono>
#include <sstream>

namespace fluxlsm {

std::string HlcTimestamp::to_string() const {
    std::ostringstream oss;
    oss << physical_ms << ":" << logical << "@" << node_id;
    return oss.str();
}

HlcTimestamp HlcTimestamp::parse(const std::string& s) {
    HlcTimestamp ts{};
    auto colon = s.find(':');
    auto at = s.find('@');
    if (colon == std::string::npos || at == std::string::npos || at <= colon) {
        return ts;
    }
    ts.physical_ms = std::stoull(s.substr(0, colon));
    ts.logical = static_cast<uint32_t>(std::stoul(s.substr(colon + 1, at - colon - 1)));
    ts.node_id = static_cast<uint32_t>(std::stoul(s.substr(at + 1)));
    return ts;
}

HybridLogicalClock::HybridLogicalClock(uint32_t node_id) : node_id_(node_id) {
    current_.physical_ms = wall_clock_ms();
    current_.logical = 0;
    current_.node_id = node_id_;
}

uint64_t HybridLogicalClock::wall_clock_ms() {
    using namespace std::chrono;
    return static_cast<uint64_t>(
        duration_cast<milliseconds>(system_clock::now().time_since_epoch()).count());
}

HlcTimestamp HybridLogicalClock::tick() {
    uint64_t pt = wall_clock_ms();
    if (pt > current_.physical_ms) {
        current_.physical_ms = pt;
        current_.logical = 0;
    } else {
        current_.logical += 1;
    }
    current_.node_id = node_id_;
    return current_;
}

HlcTimestamp HybridLogicalClock::receive(const HlcTimestamp& remote) {
    uint64_t pt = wall_clock_ms();
    uint64_t max_pt = std::max({pt, current_.physical_ms, remote.physical_ms});

    if (max_pt == current_.physical_ms && max_pt == remote.physical_ms) {
        current_.logical = std::max(current_.logical, remote.logical) + 1;
    } else if (max_pt == current_.physical_ms) {
        current_.logical += 1;
    } else if (max_pt == remote.physical_ms) {
        current_.logical = remote.logical + 1;
    } else {
        current_.logical = 0;
    }

    current_.physical_ms = max_pt;
    current_.node_id = node_id_;
    return current_;
}

} // namespace fluxlsm
