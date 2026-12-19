#pragma once

#include "fluxlsm/hlc.hpp"
#include "fluxlsm/merkle.hpp"
#include "fluxlsm/sstable.hpp"
#include "fluxlsm/wal.hpp"

#include <cstdint>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

namespace fluxlsm {

struct EngineOptions {
    std::string data_dir = "data/node-1";
    uint32_t node_id = 1;
    size_t memtable_flush_bytes = 2048; // Low default so demo shows live flushes/compaction.
    int max_levels = 4;
    size_t l0_compaction_trigger = 3;
    size_t level_size_base_files = 4;
    bool auto_compact = true;
    bool fsync_wal = false;
};

struct CompactionEvent {
    uint64_t id = 0;
    int from_level = 0;
    int to_level = 0;
    size_t input_files = 0;
    size_t output_files = 0;
    uint64_t input_entries = 0;
    uint64_t output_entries = 0;
    uint64_t tombstones_dropped = 0;
    uint64_t lww_conflicts_resolved = 0;
    double duration_ms = 0.0;
    std::string timestamp;
};

struct EngineStats {
    uint64_t puts = 0;
    uint64_t deletes = 0;
    uint64_t gets = 0;
    uint64_t bloom_hits = 0;
    uint64_t bloom_skips = 0;
    uint64_t flushes = 0;
    uint64_t compactions = 0;
    uint64_t sync_merges = 0;
    uint64_t conflicts_resolved = 0;
    uint64_t wal_bytes = 0;
    uint64_t wal_entries = 0;
    uint64_t memtable_entries = 0;
    uint64_t memtable_bytes = 0;
    uint64_t total_sst_files = 0;
    uint64_t total_sst_bytes = 0;
    uint64_t write_amp_bytes = 0;
    uint64_t user_bytes_written = 0;
};

struct UndoAction {
    std::string key;
    std::optional<CrdtRecord> previous_state;
    std::optional<CrdtRecord> new_state;
    std::string description;
};

class LsmEngine {
public:
    explicit LsmEngine(EngineOptions options);
    ~LsmEngine();

    LsmEngine(const LsmEngine&) = delete;
    LsmEngine& operator=(const LsmEngine&) = delete;

    // Local CRDT write/delete. Returns the assigned HLC timestamp.
    HlcTimestamp put(const std::string& key, const std::string& value, bool record_undo = true);
    HlcTimestamp del(const std::string& key, bool record_undo = true);

    // Apply a remote CRDT record using LWW-Register merge semantics.
    // Returns true if the remote record won and updated local state.
    bool apply_remote(const CrdtRecord& remote);

    // Point lookup across MemTable -> L0 (newest first) -> L1..Ln.
    std::optional<CrdtRecord> get(const std::string& key, bool include_tombstone = false);

    // Full merged logical view (latest LWW winner per key).
    std::vector<CrdtRecord> scan_all(bool include_tombstones = false) const;

    // Force memtable flush to L0 SSTable.
    bool flush_memtable();

    // Run leveled compaction if needed, or force compact L0 -> L1.
    bool compact_if_needed(bool force = false);

    // Undo / redo last local mutation.
    bool undo(std::string* out_msg = nullptr);
    bool redo(std::string* out_msg = nullptr);
    size_t undo_depth() const { return undo_stack_.size(); }
    size_t redo_depth() const { return redo_stack_.size(); }

    // Merkle tree for anti-entropy sync.
    MerkleTree merkle_tree() const;
    std::vector<CrdtRecord> records_in_buckets(const std::vector<size_t>& buckets) const;

    // Introspection for TUI / tests / CLI.
    const EngineOptions& options() const { return options_; }
    EngineStats stats() const;
    std::vector<std::vector<SSTableMeta>> level_metas() const;
    std::vector<CompactionEvent> compaction_history() const;
    std::vector<WalEntryView> recent_wal() const;
    std::vector<CrdtRecord> memtable_snapshot() const;
    HlcTimestamp clock_now() const { return clock_.now(); }

    void set_auto_compact(bool enabled) { options_.auto_compact = enabled; }
    bool auto_compact() const { return options_.auto_compact; }

private:
    bool overlaps(const SSTableMeta& a, const SSTableMeta& b) const;
    std::string next_sst_path(uint64_t id, int level) const;
    void save_manifest() const;
    void load_manifest();
    void recover_wal();
    void compact_level(int level);
    std::optional<CrdtRecord> get_unlocked(const std::string& key, bool include_tombstone);
    std::vector<CrdtRecord> scan_all_unlocked(bool include_tombstones) const;

    EngineOptions options_;
    HybridLogicalClock clock_;
    std::unique_ptr<WriteAheadLog> wal_;

    std::map<std::string, CrdtRecord> memtable_;
    size_t memtable_bytes_ = 0;

    std::vector<std::vector<std::shared_ptr<SSTableReader>>> levels_;
    uint64_t next_sst_id_ = 1;
    uint64_t next_compaction_id_ = 1;

    std::vector<CompactionEvent> compaction_history_;
    std::vector<UndoAction> undo_stack_;
    std::vector<UndoAction> redo_stack_;
    static constexpr size_t kMaxUndo = 64;

    mutable std::mutex mu_;
    EngineStats stats_{};
};

} // namespace fluxlsm
