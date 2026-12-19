#include "fluxlsm/cluster.hpp"

#include <chrono>
#include <sstream>

namespace fluxlsm {

LocalCluster::LocalCluster(const std::string& base_dir, size_t memtable_flush_bytes)
    : base_dir_(base_dir) {
    struct NodeSpec {
        uint32_t id;
        const char* name;
        const char* region;
    };
    const NodeSpec specs[3] = {
        {1, "edge-nyc", "us-east"},
        {2, "edge-fra", "eu-central"},
        {3, "edge-hnd", "ap-northeast"},
    };

    for (const auto& s : specs) {
        auto node = std::make_unique<ReplicaNode>();
        node->name = s.name;
        node->region = s.region;
        EngineOptions opts;
        opts.data_dir = base_dir_ + "/" + s.name;
        opts.node_id = s.id;
        opts.memtable_flush_bytes = memtable_flush_bytes;
        opts.l0_compaction_trigger = 3;
        opts.auto_compact = true;
        node->engine = std::make_unique<LsmEngine>(opts);
        nodes_.push_back(std::move(node));
    }
}

void LocalCluster::log_event(const std::string& msg) {
    event_log_.push_back(msg);
    if (event_log_.size() > kMaxEvents) {
        event_log_.erase(event_log_.begin());
    }
}

void LocalCluster::seed_demo_data() {
    auto& nyc = *nodes_[0]->engine;
    auto& fra = *nodes_[1]->engine;
    auto& hnd = *nodes_[2]->engine;

    // Seed shared baseline dataset (triggers real flushes & compaction on L0).
    for (int i = 1; i <= 36; ++i) {
        std::ostringstream k, v;
        k << "doc:workspace:" << (i < 10 ? "0" : "") << i;
        v << "{\"title\":\"Note " << i << "\",\"rev\":1,\"sync\":\"ok\"}";
        nyc.put(k.str(), v.str(), false);
    }
    nyc.flush_memtable();
    nyc.compact_if_needed(true);

    // Sync baseline to FRA and HND.
    sync_all();

    // Introduce realistic local-first divergence across regions.
    nyc.put("cfg:theme", "catppuccin-mocha", false);
    nyc.put("user:alice:status", "editing-spec-v2", false);
    fra.put("user:alice:status", "reviewing-pr-42", false); // LWW conflict!
    fra.put("cfg:region_pin", "eu-strict", false);
    hnd.put("sensor:edge-09:temp", "23.4C", false);
    hnd.put("doc:workspace:07", "{\"title\":\"Note 7\",\"rev\":2,\"sync\":\"local\"}", false);

    // Simulate network partition on edge-hnd so the UI shows live divergence immediately.
    nodes_[2]->partitioned = true;
    log_event("Demo seeded: 3 replicas, 36 baseline docs, LWW conflict ready.");
    log_event("Partition active on edge-hnd (ap-northeast). Press 'p' to heal, 's' to sync.");
}

SyncReport LocalCluster::sync_pair(size_t a_idx, size_t b_idx) {
    SyncReport report;
    if (a_idx >= nodes_.size() || b_idx >= nodes_.size() || a_idx == b_idx) return report;

    auto& na = *nodes_[a_idx];
    auto& nb = *nodes_[b_idx];
    if (na.partitioned || nb.partitioned) {
        report.pairs_skipped_partition = 1;
        return report;
    }

    auto t0 = std::chrono::steady_clock::now();
    report.pairs_checked = 1;

    MerkleTree mt_a = na.engine->merkle_tree();
    MerkleTree mt_b = nb.engine->merkle_tree();
    if (mt_a.root_hash() != mt_b.root_hash()) {
        auto diffs = mt_a.diff_buckets(mt_b);
        report.buckets_diffed = diffs.size();

        auto from_a = na.engine->records_in_buckets(diffs);
        auto from_b = nb.engine->records_in_buckets(diffs);
        report.records_sent = from_a.size() + from_b.size();

        for (const auto& r : from_a) {
            if (nb.engine->apply_remote(r)) report.records_applied += 1;
        }
        for (const auto& r : from_b) {
            if (na.engine->apply_remote(r)) report.records_applied += 1;
        }
    }

    auto t1 = std::chrono::steady_clock::now();
    report.duration_ms = std::chrono::duration<double, std::milli>(t1 - t0).count();
    return report;
}

SyncReport LocalCluster::sync_all() {
    SyncReport total;
    auto t0 = std::chrono::steady_clock::now();

    for (size_t i = 0; i < nodes_.size(); ++i) {
        for (size_t j = i + 1; j < nodes_.size(); ++j) {
            SyncReport r = sync_pair(i, j);
            total.pairs_checked += r.pairs_checked;
            total.pairs_skipped_partition += r.pairs_skipped_partition;
            total.buckets_diffed += r.buckets_diffed;
            total.records_sent += r.records_sent;
            total.records_applied += r.records_applied;
        }
    }

    auto t1 = std::chrono::steady_clock::now();
    total.duration_ms = std::chrono::duration<double, std::milli>(t1 - t0).count();
    last_sync_ = total;

    std::ostringstream oss;
    oss << "Sync: checked=" << total.pairs_checked
        << " skipped=" << total.pairs_skipped_partition
        << " diff_buckets=" << total.buckets_diffed
        << " applied=" << total.records_applied
        << " (" << total.duration_ms << "ms)";
    log_event(oss.str());
    return total;
}

void LocalCluster::toggle_partition(size_t node_idx) {
    if (node_idx >= nodes_.size()) return;
    nodes_[node_idx]->partitioned = !nodes_[node_idx]->partitioned;
    log_event(nodes_[node_idx]->name + (nodes_[node_idx]->partitioned ? " PARTITIONED" : " HEALED"));
}

bool LocalCluster::is_partitioned(size_t node_idx) const {
    if (node_idx >= nodes_.size()) return false;
    return nodes_[node_idx]->partitioned;
}

} // namespace fluxlsm
