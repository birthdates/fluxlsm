#include "fluxlsm/merkle.hpp"

#include "fluxlsm/crc32.hpp"

#include <sstream>

namespace fluxlsm {

MerkleTree::MerkleTree(size_t num_buckets)
    : bucket_hashes_(num_buckets == 0 ? kDefaultBuckets : num_buckets, 0) {}

size_t MerkleTree::bucket_for_key(const std::string& key, size_t num_buckets) {
    return static_cast<size_t>(fnv1a_64(key) % num_buckets);
}

void MerkleTree::rebuild(const std::vector<CrdtRecord>& records) {
    std::fill(bucket_hashes_.begin(), bucket_hashes_.end(), 14695981039346656037ULL);

    for (const auto& rec : records) {
        size_t b = bucket_for_key(rec.key, bucket_hashes_.size());
        std::ostringstream oss;
        oss << rec.key << '\0' << rec.value << '\0' << (rec.tombstone ? '1' : '0')
            << '\0' << rec.ts.physical_ms << ':' << rec.ts.logical << '@' << rec.ts.node_id;
        uint64_t h = fnv1a_64(oss.str());
        // Commutative XOR + mix so insertion order does not matter.
        bucket_hashes_[b] ^= (h + 0x9e3779b97f4a7c15ULL + (bucket_hashes_[b] << 6) + (bucket_hashes_[b] >> 2));
    }

    compute_root();
}

void MerkleTree::compute_root() {
    uint64_t root = 14695981039346656037ULL;
    for (size_t i = 0; i < bucket_hashes_.size(); ++i) {
        uint64_t h = bucket_hashes_[i] ^ (static_cast<uint64_t>(i) * 1099511628211ULL);
        root ^= h;
        root *= 1099511628211ULL;
    }
    root_hash_ = root;
}

std::vector<size_t> MerkleTree::diff_buckets(const MerkleTree& other) const {
    std::vector<size_t> diffs;
    size_t n = std::min(bucket_hashes_.size(), other.bucket_hashes_.size());
    for (size_t i = 0; i < n; ++i) {
        if (bucket_hashes_[i] != other.bucket_hashes_[i]) {
            diffs.push_back(i);
        }
    }
    return diffs;
}

} // namespace fluxlsm
