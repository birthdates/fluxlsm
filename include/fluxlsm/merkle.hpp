#pragma once

#include "fluxlsm/hlc.hpp"

#include <cstdint>
#include <string>
#include <vector>

namespace fluxlsm {

// Fixed-bucket Merkle hash tree over the keyspace for fast anti-entropy sync.
class MerkleTree {
public:
    static constexpr size_t kDefaultBuckets = 16;

    explicit MerkleTree(size_t num_buckets = kDefaultBuckets);

    void rebuild(const std::vector<CrdtRecord>& records);

    uint64_t root_hash() const { return root_hash_; }
    const std::vector<uint64_t>& bucket_hashes() const { return bucket_hashes_; }
    size_t num_buckets() const { return bucket_hashes_.size(); }

    // Return indices of buckets whose hashes differ from `other`.
    std::vector<size_t> diff_buckets(const MerkleTree& other) const;

    static size_t bucket_for_key(const std::string& key, size_t num_buckets);

private:
    void compute_root();

    std::vector<uint64_t> bucket_hashes_;
    uint64_t root_hash_ = 0;
};

} // namespace fluxlsm
