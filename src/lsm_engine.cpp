#include "fluxlsm/lsm_engine.hpp"

#include <algorithm>
#include <chrono>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <sstream>

namespace fluxlsm {

namespace {
std::string now_hhmmss() {
    auto now = std::chrono::system_clock::now();
    std::time_t t = std::chrono::system_clock::to_time_t(now);
    std::tm tm_buf{};
#ifdef _WIN32
    localtime_s(&tm_buf, &t);
#else
    localtime_r(&t, &tm_buf);
#endif
    std::ostringstream oss;
    oss << std::put_time(&tm_buf, "%H:%M:%S");
    return oss.str();
}
} // namespace

LsmEngine::LsmEngine(EngineOptions options)
    : options_(std::move(options)),
      clock_(options_.node_id),
      levels_(static_cast<size_t>(std::max(2, options_.max_levels))) {
    std::filesystem::create_directories(options_.data_dir);
    wal_ = std::make_unique<WriteAheadLog>(options_.data_dir + "/active.wal");
    load_manifest();
    recover_wal();
}

LsmEngine::~LsmEngine() {
    std::lock_guard<std::mutex> lock(mu_);
    save_manifest();
}

std::string LsmEngine::next_sst_path(uint64_t id, int level) const {
    std::ostringstream oss;
    oss << options_.data_dir << "/L" << level << "_"
        << std::setw(6) << std::setfill('0') << id << ".sst";
    return oss.str();
}

void LsmEngine::save_manifest() const {
    std::string path = options_.data_dir + "/MANIFEST";
    std::ofstream out(path, std::ios::trunc);
    if (!out.is_open()) return;
    out << "next_sst_id " << next_sst_id_ << "\n";
    for (size_t lvl = 0; lvl < levels_.size(); ++lvl) {
        for (const auto& reader : levels_[lvl]) {
            const auto& m = reader->meta();
            out << "sst " << m.id << " " << lvl << " " << m.created_seq << " "
                << m.tombstone_count << " " << m.path << "\n";
        }
    }
}

void LsmEngine::load_manifest() {
    std::string path = options_.data_dir + "/MANIFEST";
    std::ifstream in(path);
    if (!in.is_open()) return;
    std::string tag;
    while (in >> tag) {
        if (tag == "next_sst_id") {
            in >> next_sst_id_;
        } else if (tag == "sst") {
            SSTableMeta m;
            if (in >> m.id >> m.level >> m.created_seq >> m.tombstone_count >> m.path) {
                if (m.level >= 0 && static_cast<size_t>(m.level) < levels_.size() &&
                    std::filesystem::exists(m.path)) {
                    auto reader = std::make_shared<SSTableReader>(m);
                    if (reader->load_metadata()) {
                        levels_[static_cast<size_t>(m.level)].push_back(std::move(reader));
                    }
                }
            }
        }
    }
}

void LsmEngine::recover_wal() {
    auto entries = wal_->recover();
    for (const auto& e : entries) {
        clock_.receive(e.record.ts);
        auto it = memtable_.find(e.record.key);
        if (it == memtable_.end() || it->second.superseded_by(e.record)) {
            if (it != memtable_.end()) {
                memtable_bytes_ -= std::min(memtable_bytes_, it->second.encoded_size());
            }
            memtable_bytes_ += e.record.encoded_size();
            memtable_[e.record.key] = e.record;
        }
    }
}

HlcTimestamp LsmEngine::put(const std::string& key, const std::string& value, bool record_undo) {
    std::lock_guard<std::mutex> lock(mu_);
    std::optional<CrdtRecord> prev;
    if (record_undo) {
        prev = get_unlocked(key, true);
    }

    HlcTimestamp ts = clock_.tick();
    CrdtRecord rec{key, value, false, ts};
    wal_->append(WalOp::Put, rec);
    if (options_.fsync_wal) wal_->sync();

    auto it = memtable_.find(key);
    if (it != memtable_.end()) {
        memtable_bytes_ -= std::min(memtable_bytes_, it->second.encoded_size());
    }
    memtable_bytes_ += rec.encoded_size();
    memtable_[key] = rec;

    stats_.puts += 1;
    stats_.user_bytes_written += key.size() + value.size();
    stats_.write_amp_bytes += rec.encoded_size();

    if (record_undo) {
        undo_stack_.push_back(UndoAction{key, prev, rec, "PUT " + key});
        if (undo_stack_.size() > kMaxUndo) undo_stack_.erase(undo_stack_.begin());
        redo_stack_.clear();
    }

    if (memtable_bytes_ >= options_.memtable_flush_bytes) {
        // Inline flush without re-locking.
        std::vector<CrdtRecord> sorted;
        sorted.reserve(memtable_.size());
        for (const auto& [k, v] : memtable_) sorted.push_back(v);
        if (!sorted.empty()) {
            uint64_t id = next_sst_id_++;
            std::string path = next_sst_path(id, 0);
            SSTableMeta meta = SSTableWriter::write(path, id, 0, sorted, wal_->last_seq());
            auto reader = std::make_shared<SSTableReader>(meta);
            reader->load_metadata();
            levels_[0].push_back(std::move(reader));
            memtable_.clear();
            memtable_bytes_ = 0;
            wal_->reset();
            stats_.flushes += 1;
            stats_.write_amp_bytes += meta.file_size_bytes;
            save_manifest();
            if (options_.auto_compact && levels_[0].size() >= options_.l0_compaction_trigger) {
                compact_level(0);
            }
        }
    }
    return ts;
}

HlcTimestamp LsmEngine::del(const std::string& key, bool record_undo) {
    std::lock_guard<std::mutex> lock(mu_);
    std::optional<CrdtRecord> prev;
    if (record_undo) {
        prev = get_unlocked(key, true);
    }

    HlcTimestamp ts = clock_.tick();
    CrdtRecord rec{key, "", true, ts};
    wal_->append(WalOp::Delete, rec);
    if (options_.fsync_wal) wal_->sync();

    auto it = memtable_.find(key);
    if (it != memtable_.end()) {
        memtable_bytes_ -= std::min(memtable_bytes_, it->second.encoded_size());
    }
    memtable_bytes_ += rec.encoded_size();
    memtable_[key] = rec;

    stats_.deletes += 1;
    stats_.write_amp_bytes += rec.encoded_size();

    if (record_undo) {
        undo_stack_.push_back(UndoAction{key, prev, rec, "DEL " + key});
        if (undo_stack_.size() > kMaxUndo) undo_stack_.erase(undo_stack_.begin());
        redo_stack_.clear();
    }
    return ts;
}

bool LsmEngine::apply_remote(const CrdtRecord& remote) {
    std::lock_guard<std::mutex> lock(mu_);
    clock_.receive(remote.ts);

    auto existing = get_unlocked(remote.key, true);
    if (existing.has_value()) {
        if (!existing->superseded_by(remote)) {
            stats_.conflicts_resolved += 1;
            return false;
        }
        stats_.conflicts_resolved += 1;
    }

    wal_->append(WalOp::SyncMerge, remote);
    auto it = memtable_.find(remote.key);
    if (it != memtable_.end()) {
        memtable_bytes_ -= std::min(memtable_bytes_, it->second.encoded_size());
    }
    memtable_bytes_ += remote.encoded_size();
    memtable_[remote.key] = remote;
    stats_.sync_merges += 1;
    stats_.write_amp_bytes += remote.encoded_size();
    return true;
}

std::optional<CrdtRecord> LsmEngine::get_unlocked(const std::string& key, bool include_tombstone) {
    stats_.gets += 1;

    auto it = memtable_.find(key);
    if (it != memtable_.end()) {
        if (it->second.tombstone && !include_tombstone) return std::nullopt;
        return it->second;
    }

    std::optional<CrdtRecord> best;
    for (size_t lvl = 0; lvl < levels_.size(); ++lvl) {
        const auto& files = levels_[lvl];
        // Iterate newest first for L0.
        for (auto rit = files.rbegin(); rit != files.rend(); ++rit) {
            bool skipped = false;
            auto found = (*rit)->get(key, &skipped);
            if (skipped) {
                stats_.bloom_skips += 1;
            } else if (found.has_value()) {
                stats_.bloom_hits += 1;
                if (!best.has_value() || best->superseded_by(*found)) {
                    best = std::move(found);
                }
            }
        }
    }

    if (!best.has_value()) return std::nullopt;
    if (best->tombstone && !include_tombstone) return std::nullopt;
    return best;
}

std::optional<CrdtRecord> LsmEngine::get(const std::string& key, bool include_tombstone) {
    std::lock_guard<std::mutex> lock(mu_);
    return get_unlocked(key, include_tombstone);
}

std::vector<CrdtRecord> LsmEngine::scan_all_unlocked(bool include_tombstones) const {
    std::map<std::string, CrdtRecord> merged;

    // Bottom-up SSTables so higher levels are considered, then LWW-merged.
    for (int lvl = static_cast<int>(levels_.size()) - 1; lvl >= 0; --lvl) {
        for (const auto& reader : levels_[static_cast<size_t>(lvl)]) {
            for (const auto& rec : reader->scan_all()) {
                auto it = merged.find(rec.key);
                if (it == merged.end() || it->second.superseded_by(rec)) {
                    merged[rec.key] = rec;
                }
            }
        }
    }

    for (const auto& [k, rec] : memtable_) {
        auto it = merged.find(k);
        if (it == merged.end() || it->second.superseded_by(rec)) {
            merged[k] = rec;
        }
    }

    std::vector<CrdtRecord> out;
    out.reserve(merged.size());
    for (auto& [k, rec] : merged) {
        if (!rec.tombstone || include_tombstones) {
            out.push_back(std::move(rec));
        }
    }
    return out;
}

std::vector<CrdtRecord> LsmEngine::scan_all(bool include_tombstones) const {
    std::lock_guard<std::mutex> lock(mu_);
    return scan_all_unlocked(include_tombstones);
}

bool LsmEngine::flush_memtable() {
    std::lock_guard<std::mutex> lock(mu_);
    if (memtable_.empty()) return false;

    std::vector<CrdtRecord> sorted;
    sorted.reserve(memtable_.size());
    for (const auto& [k, v] : memtable_) sorted.push_back(v);

    uint64_t id = next_sst_id_++;
    std::string path = next_sst_path(id, 0);
    SSTableMeta meta = SSTableWriter::write(path, id, 0, sorted, wal_->last_seq());
    auto reader = std::make_shared<SSTableReader>(meta);
    reader->load_metadata();
    levels_[0].push_back(std::move(reader));

    memtable_.clear();
    memtable_bytes_ = 0;
    wal_->reset();
    stats_.flushes += 1;
    stats_.write_amp_bytes += meta.file_size_bytes;
    save_manifest();

    if (options_.auto_compact && levels_[0].size() >= options_.l0_compaction_trigger) {
        compact_level(0);
    }
    return true;
}

bool LsmEngine::overlaps(const SSTableMeta& a, const SSTableMeta& b) const {
    return !(a.max_key < b.min_key || b.max_key < a.min_key);
}

void LsmEngine::compact_level(int level) {
    if (level < 0 || static_cast<size_t>(level + 1) >= levels_.size()) return;
    auto& src_files = levels_[static_cast<size_t>(level)];
    auto& dst_files = levels_[static_cast<size_t>(level + 1)];
    if (src_files.empty()) return;

    auto t0 = std::chrono::steady_clock::now();

    std::string min_k = src_files.front()->meta().min_key;
    std::string max_k = src_files.front()->meta().max_key;
    for (const auto& f : src_files) {
        if (f->meta().min_key < min_k) min_k = f->meta().min_key;
        if (f->meta().max_key > max_k) max_k = f->meta().max_key;
    }

    SSTableMeta range_meta;
    range_meta.min_key = min_k;
    range_meta.max_key = max_k;

    std::vector<std::shared_ptr<SSTableReader>> dst_overlapping;
    std::vector<std::shared_ptr<SSTableReader>> dst_kept;
    for (auto& df : dst_files) {
        if (overlaps(range_meta, df->meta())) {
            dst_overlapping.push_back(df);
        } else {
            dst_kept.push_back(df);
        }
    }

    std::map<std::string, CrdtRecord> merged;
    uint64_t input_entries = 0;
    uint64_t conflicts = 0;

    auto merge_reader = [&](const std::shared_ptr<SSTableReader>& r) {
        for (const auto& rec : r->scan_all()) {
            input_entries += 1;
            auto it = merged.find(rec.key);
            if (it == merged.end()) {
                merged[rec.key] = rec;
            } else {
                conflicts += 1;
                if (it->second.superseded_by(rec)) {
                    it->second = rec;
                }
            }
        }
    };

    for (const auto& sf : src_files) merge_reader(sf);
    for (const auto& df : dst_overlapping) merge_reader(df);

    // Drop tombstones only when compacting into the bottommost level.
    bool is_bottom = (static_cast<size_t>(level + 1) == levels_.size() - 1);
    std::vector<CrdtRecord> output;
    output.reserve(merged.size());
    uint64_t tombstones_dropped = 0;
    for (auto& [k, rec] : merged) {
        if (rec.tombstone && is_bottom) {
            tombstones_dropped += 1;
            continue;
        }
        output.push_back(std::move(rec));
    }

    size_t in_count = src_files.size() + dst_overlapping.size();
    std::vector<std::string> files_to_remove;
    for (const auto& sf : src_files) files_to_remove.push_back(sf->meta().path);
    for (const auto& df : dst_overlapping) files_to_remove.push_back(df->meta().path);

    src_files.clear();
    dst_files = std::move(dst_kept);

    size_t out_files = 0;
    if (!output.empty()) {
        uint64_t id = next_sst_id_++;
        std::string out_path = next_sst_path(id, level + 1);
        SSTableMeta out_meta = SSTableWriter::write(out_path, id, level + 1, output, wal_->last_seq());
        auto reader = std::make_shared<SSTableReader>(out_meta);
        reader->load_metadata();
        dst_files.push_back(std::move(reader));
        stats_.write_amp_bytes += out_meta.file_size_bytes;
        out_files = 1;
    }

    for (const auto& p : files_to_remove) {
        std::error_code ec;
        std::filesystem::remove(p, ec);
    }

    auto t1 = std::chrono::steady_clock::now();
    double ms = std::chrono::duration<double, std::milli>(t1 - t0).count();

    CompactionEvent ev;
    ev.id = next_compaction_id_++;
    ev.from_level = level;
    ev.to_level = level + 1;
    ev.input_files = in_count;
    ev.output_files = out_files;
    ev.input_entries = input_entries;
    ev.output_entries = output.size();
    ev.tombstones_dropped = tombstones_dropped;
    ev.lww_conflicts_resolved = conflicts;
    ev.duration_ms = ms;
    ev.timestamp = now_hhmmss();

    compaction_history_.push_back(std::move(ev));
    if (compaction_history_.size() > 32) {
        compaction_history_.erase(compaction_history_.begin());
    }

    stats_.compactions += 1;
    stats_.conflicts_resolved += conflicts;
    save_manifest();

    // Cascade if next level exceeds budget.
    size_t max_next = options_.level_size_base_files * (1u << static_cast<size_t>(level + 1));
    if (dst_files.size() > max_next && static_cast<size_t>(level + 2) < levels_.size()) {
        compact_level(level + 1);
    }
}

bool LsmEngine::compact_if_needed(bool force) {
    std::lock_guard<std::mutex> lock(mu_);
    if (!levels_[0].empty() && (force || levels_[0].size() >= options_.l0_compaction_trigger)) {
        compact_level(0);
        return true;
    }
    return false;
}

bool LsmEngine::undo(std::string* out_msg) {
    std::lock_guard<std::mutex> lock(mu_);
    if (undo_stack_.empty()) {
        if (out_msg) *out_msg = "Nothing to undo.";
        return false;
    }
    UndoAction act = std::move(undo_stack_.back());
    undo_stack_.pop_back();

    HlcTimestamp ts = clock_.tick();
    CrdtRecord rec;
    if (act.previous_state.has_value() && !act.previous_state->tombstone) {
        rec = CrdtRecord{act.key, act.previous_state->value, false, ts};
        wal_->append(WalOp::Put, rec);
    } else {
        rec = CrdtRecord{act.key, "", true, ts};
        wal_->append(WalOp::Delete, rec);
    }
    memtable_[act.key] = rec;
    redo_stack_.push_back(act);
    if (out_msg) *out_msg = "Undid: " + act.description;
    return true;
}

bool LsmEngine::redo(std::string* out_msg) {
    std::lock_guard<std::mutex> lock(mu_);
    if (redo_stack_.empty()) {
        if (out_msg) *out_msg = "Nothing to redo.";
        return false;
    }
    UndoAction act = std::move(redo_stack_.back());
    redo_stack_.pop_back();

    HlcTimestamp ts = clock_.tick();
    if (act.new_state.has_value()) {
        CrdtRecord rec{act.key, act.new_state->value, act.new_state->tombstone, ts};
        wal_->append(rec.tombstone ? WalOp::Delete : WalOp::Put, rec);
        memtable_[act.key] = rec;
    }
    undo_stack_.push_back(act);
    if (out_msg) *out_msg = "Redid: " + act.description;
    return true;
}

MerkleTree LsmEngine::merkle_tree() const {
    std::lock_guard<std::mutex> lock(mu_);
    auto all = scan_all_unlocked(true);
    MerkleTree mt;
    mt.rebuild(all);
    return mt;
}

std::vector<CrdtRecord> LsmEngine::records_in_buckets(const std::vector<size_t>& buckets) const {
    std::lock_guard<std::mutex> lock(mu_);
    auto all = scan_all_unlocked(true);
    std::vector<CrdtRecord> out;
    for (const auto& r : all) {
        size_t b = MerkleTree::bucket_for_key(r.key, MerkleTree::kDefaultBuckets);
        if (std::find(buckets.begin(), buckets.end(), b) != buckets.end()) {
            out.push_back(r);
        }
    }
    return out;
}

EngineStats LsmEngine::stats() const {
    std::lock_guard<std::mutex> lock(mu_);
    EngineStats s = stats_;
    s.wal_bytes = wal_->size_bytes();
    s.wal_entries = wal_->entry_count();
    s.memtable_entries = memtable_.size();
    s.memtable_bytes = memtable_bytes_;
    s.total_sst_files = 0;
    s.total_sst_bytes = 0;
    for (const auto& lvl : levels_) {
        s.total_sst_files += lvl.size();
        for (const auto& r : lvl) {
            s.total_sst_bytes += r->meta().file_size_bytes;
        }
    }
    return s;
}

std::vector<std::vector<SSTableMeta>> LsmEngine::level_metas() const {
    std::lock_guard<std::mutex> lock(mu_);
    std::vector<std::vector<SSTableMeta>> out(levels_.size());
    for (size_t i = 0; i < levels_.size(); ++i) {
        for (const auto& r : levels_[i]) {
            out[i].push_back(r->meta());
        }
    }
    return out;
}

std::vector<CompactionEvent> LsmEngine::compaction_history() const {
    std::lock_guard<std::mutex> lock(mu_);
    return compaction_history_;
}

std::vector<WalEntryView> LsmEngine::recent_wal() const {
    std::lock_guard<std::mutex> lock(mu_);
    return wal_->recent_entries();
}

std::vector<CrdtRecord> LsmEngine::memtable_snapshot() const {
    std::lock_guard<std::mutex> lock(mu_);
    std::vector<CrdtRecord> out;
    out.reserve(memtable_.size());
    for (const auto& [k, v] : memtable_) out.push_back(v);
    return out;
}

} // namespace fluxlsm
