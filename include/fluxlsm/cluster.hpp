#pragma once

#include "fluxlsm/lsm_engine.hpp"

#include <memory>
#include <string>
#include <vector>

namespace fluxlsm {

struct SyncReport {
    size_t pairs_checked = 0;
    size_t pairs_skipped_partition = 0;
    size_t buckets_diffed = 0;
    size_t records_sent = 0;
    size_t records_applied = 0;
    size_t conflicts_resolved = 0;
    double duration_ms = 0.0;
};

struct ReplicaNode {
    std::string name;
    std::string region;
    bool partitioned = false;
    std::unique_ptr<LsmEngine> engine;
};

// In-process local-first replica cluster demonstrating HLC + LWW-CRDT + Merkle anti-entropy.
class LocalCluster {
public:
    explicit LocalCluster(const std::string& base_dir, size_t memtable_flush_bytes = 2048);

    void seed_demo_data();

    // Sync all connected (non-partitioned) node pairs using Merkle diffing.
    SyncReport sync_all();

    // Sync two specific nodes by index.
    SyncReport sync_pair(size_t a_idx, size_t b_idx);

    void toggle_partition(size_t node_idx);
    bool is_partitioned(size_t node_idx) const;

    ReplicaNode& node(size_t idx) { return *nodes_.at(idx); }
    const ReplicaNode& node(size_t idx) const { return *nodes_.at(idx); }
    size_t size() const { return nodes_.size(); }

    const SyncReport& last_sync() const { return last_sync_; }
    const std::vector<std::string>& event_log() const { return event_log_; }
    void log_event(const std::string& msg);

private:
    std::string base_dir_;
    std::vector<std::unique_ptr<ReplicaNode>> nodes_;
    SyncReport last_sync_{};
    std::vector<std::string> event_log_;
    static constexpr size_t kMaxEvents = 48;
};

} // namespace fluxlsm
