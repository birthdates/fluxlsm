#pragma once

#include "fluxlsm/hlc.hpp"

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace fluxlsm {

// Compact bitset Bloom filter used per SSTable for fast negative lookups.
class BloomFilter {
public:
    explicit BloomFilter(size_t num_bits = 1024, uint32_t num_hashes = 4);

    void add(const std::string& key);
    bool might_contain(const std::string& key) const;

    const std::vector<uint8_t>& bytes() const { return bits_; }
    uint32_t num_hashes() const { return num_hashes_; }
    size_t num_bits() const { return bits_.size() * 8; }

    static BloomFilter from_bytes(std::vector<uint8_t> data, uint32_t num_hashes);

private:
    std::vector<uint8_t> bits_;
    uint32_t num_hashes_;
};

struct SSTableMeta {
    uint64_t id = 0;
    int level = 0;
    std::string path;
    std::string min_key;
    std::string max_key;
    uint64_t entry_count = 0;
    uint64_t tombstone_count = 0;
    uint64_t file_size_bytes = 0;
    uint64_t created_seq = 0;
};

class SSTableWriter {
public:
    static SSTableMeta write(
        const std::string& path,
        uint64_t id,
        int level,
        const std::vector<CrdtRecord>& sorted_records,
        uint64_t created_seq);
};

class SSTableReader {
public:
    explicit SSTableReader(SSTableMeta meta);

    bool load_metadata();
    std::optional<CrdtRecord> get(const std::string& key, bool* bloom_rejected = nullptr) const;
    std::vector<CrdtRecord> scan_all() const;

    const SSTableMeta& meta() const { return meta_; }
    const BloomFilter& bloom() const { return bloom_; }

private:
    struct IndexEntry {
        std::string key;
        uint64_t offset = 0;
    };

    SSTableMeta meta_;
    BloomFilter bloom_{1024, 4};
    std::vector<IndexEntry> index_;
    bool loaded_ = false;
};

} // namespace fluxlsm
