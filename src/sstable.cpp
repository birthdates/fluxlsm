#include "fluxlsm/sstable.hpp"

#include "fluxlsm/crc32.hpp"

#include <cstring>
#include <filesystem>
#include <fstream>

namespace fluxlsm {

namespace {
constexpr uint32_t kSstMagic = 0x464C5354u; // "FLST"

template <typename T>
void write_le(std::ostream& os, T val) {
    os.write(reinterpret_cast<const char*>(&val), sizeof(T));
}

template <typename T>
bool read_le(std::istream& is, T& val) {
    return static_cast<bool>(is.read(reinterpret_cast<char*>(&val), sizeof(T)));
}

void write_str(std::ostream& os, const std::string& s) {
    uint32_t len = static_cast<uint32_t>(s.size());
    write_le(os, len);
    if (len > 0) os.write(s.data(), len);
}

bool read_str(std::istream& is, std::string& s) {
    uint32_t len = 0;
    if (!read_le(is, len) || len > (16u * 1024u * 1024u)) return false;
    s.resize(len);
    if (len > 0 && !is.read(s.data(), len)) return false;
    return true;
}

void write_record(std::ostream& os, const CrdtRecord& r) {
    write_str(os, r.key);
    write_str(os, r.value);
    uint8_t tomb = r.tombstone ? 1 : 0;
    write_le(os, tomb);
    write_le(os, r.ts.physical_ms);
    write_le(os, r.ts.logical);
    write_le(os, r.ts.node_id);
}

bool read_record(std::istream& is, CrdtRecord& r) {
    uint8_t tomb = 0;
    if (!read_str(is, r.key)) return false;
    if (!read_str(is, r.value)) return false;
    if (!read_le(is, tomb)) return false;
    if (!read_le(is, r.ts.physical_ms)) return false;
    if (!read_le(is, r.ts.logical)) return false;
    if (!read_le(is, r.ts.node_id)) return false;
    r.tombstone = (tomb != 0);
    return true;
}
} // namespace

BloomFilter::BloomFilter(size_t num_bits, uint32_t num_hashes)
    : bits_((num_bits + 7) / 8, 0), num_hashes_(num_hashes == 0 ? 4 : num_hashes) {
    if (bits_.empty()) bits_.resize(128, 0);
}

void BloomFilter::add(const std::string& key) {
    uint64_t h1 = fnv1a_64(key);
    uint64_t h2 = crc32(key);
    if (h2 == 0) h2 = 0x9e3779b9u;
    size_t m = num_bits();
    for (uint32_t i = 0; i < num_hashes_; ++i) {
        size_t bit = static_cast<size_t>((h1 + i * h2) % m);
        bits_[bit / 8] |= static_cast<uint8_t>(1u << (bit % 8));
    }
}

bool BloomFilter::might_contain(const std::string& key) const {
    uint64_t h1 = fnv1a_64(key);
    uint64_t h2 = crc32(key);
    if (h2 == 0) h2 = 0x9e3779b9u;
    size_t m = num_bits();
    for (uint32_t i = 0; i < num_hashes_; ++i) {
        size_t bit = static_cast<size_t>((h1 + i * h2) % m);
        if ((bits_[bit / 8] & static_cast<uint8_t>(1u << (bit % 8))) == 0) {
            return false;
        }
    }
    return true;
}

BloomFilter BloomFilter::from_bytes(std::vector<uint8_t> data, uint32_t num_hashes) {
    BloomFilter bf;
    bf.bits_ = std::move(data);
    if (bf.bits_.empty()) bf.bits_.resize(128, 0);
    bf.num_hashes_ = num_hashes == 0 ? 4 : num_hashes;
    return bf;
}

SSTableMeta SSTableWriter::write(
    const std::string& path,
    uint64_t id,
    int level,
    const std::vector<CrdtRecord>& sorted_records,
    uint64_t created_seq) {
    std::filesystem::path p(path);
    if (p.has_parent_path()) {
        std::filesystem::create_directories(p.parent_path());
    }

    SSTableMeta meta;
    meta.id = id;
    meta.level = level;
    meta.path = path;
    meta.entry_count = sorted_records.size();
    meta.created_seq = created_seq;

    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    if (!out.is_open()) return meta;

    size_t bloom_bits = std::max<size_t>(1024, sorted_records.size() * 12);
    BloomFilter bloom(bloom_bits, 4);
    std::vector<std::pair<std::string, uint64_t>> index;
    index.reserve(sorted_records.size());

    for (const auto& rec : sorted_records) {
        if (meta.min_key.empty()) meta.min_key = rec.key;
        meta.max_key = rec.key;
        if (rec.tombstone) meta.tombstone_count += 1;

        uint64_t off = static_cast<uint64_t>(out.tellp());
        index.emplace_back(rec.key, off);
        bloom.add(rec.key);
        write_record(out, rec);
    }

    // Write sparse-ready index block (every entry for fast O(log N) binary search).
    uint64_t index_offset = static_cast<uint64_t>(out.tellp());
    uint32_t index_count = static_cast<uint32_t>(index.size());
    write_le(out, index_count);
    for (const auto& [k, off] : index) {
        write_str(out, k);
        write_le(out, off);
    }

    // Write Bloom filter block.
    uint64_t bloom_offset = static_cast<uint64_t>(out.tellp());
    uint32_t bloom_hashes = bloom.num_hashes();
    uint32_t bloom_len = static_cast<uint32_t>(bloom.bytes().size());
    write_le(out, bloom_hashes);
    write_le(out, bloom_len);
    out.write(reinterpret_cast<const char*>(bloom.bytes().data()), bloom_len);

    // Write fixed-size footer (24 bytes): index_offset, bloom_offset, magic, version.
    write_le<uint64_t>(out, index_offset);
    write_le<uint64_t>(out, bloom_offset);
    write_le<uint32_t>(out, kSstMagic);
    write_le<uint32_t>(out, 1u);

    out.flush();
    meta.file_size_bytes = static_cast<uint64_t>(out.tellp());
    out.close();
    return meta;
}

SSTableReader::SSTableReader(SSTableMeta meta) : meta_(std::move(meta)) {}

bool SSTableReader::load_metadata() {
    std::ifstream in(meta_.path, std::ios::binary);
    if (!in.is_open()) return false;

    in.seekg(0, std::ios::end);
    auto file_size = static_cast<uint64_t>(in.tellg());
    if (file_size < 24) return false;
    meta_.file_size_bytes = file_size;

    in.seekg(static_cast<std::streamoff>(file_size - 24), std::ios::beg);
    uint64_t index_offset = 0, bloom_offset = 0;
    uint32_t magic = 0, version = 0;
    if (!read_le(in, index_offset) || !read_le(in, bloom_offset) ||
        !read_le(in, magic) || !read_le(in, version)) {
        return false;
    }
    if (magic != kSstMagic || version != 1u || index_offset > file_size || bloom_offset > file_size) {
        return false;
    }

    in.seekg(static_cast<std::streamoff>(index_offset), std::ios::beg);
    uint32_t index_count = 0;
    if (!read_le(in, index_count)) return false;
    index_.clear();
    index_.reserve(index_count);
    for (uint32_t i = 0; i < index_count; ++i) {
        IndexEntry e;
        if (!read_str(in, e.key) || !read_le(in, e.offset)) return false;
        index_.push_back(std::move(e));
    }
    meta_.entry_count = index_.size();
    if (!index_.empty()) {
        meta_.min_key = index_.front().key;
        meta_.max_key = index_.back().key;
    }

    in.seekg(static_cast<std::streamoff>(bloom_offset), std::ios::beg);
    uint32_t bloom_hashes = 4, bloom_len = 0;
    if (!read_le(in, bloom_hashes) || !read_le(in, bloom_len) || bloom_len > (8u * 1024u * 1024u)) {
        return false;
    }
    std::vector<uint8_t> bdata(bloom_len);
    if (!in.read(reinterpret_cast<char*>(bdata.data()), bloom_len)) return false;
    bloom_ = BloomFilter::from_bytes(std::move(bdata), bloom_hashes);

    loaded_ = true;
    return true;
}

std::optional<CrdtRecord> SSTableReader::get(const std::string& key, bool* bloom_rejected) const {
    if (bloom_rejected) *bloom_rejected = false;
    if (!loaded_) return std::nullopt;
    if (meta_.entry_count == 0 || key < meta_.min_key || key > meta_.max_key) {
        return std::nullopt;
    }
    if (!bloom_.might_contain(key)) {
        if (bloom_rejected) *bloom_rejected = true;
        return std::nullopt;
    }

    // Binary search index block.
    size_t lo = 0, hi = index_.size();
    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2;
        if (index_[mid].key == key) {
            std::ifstream in(meta_.path, std::ios::binary);
            if (!in.is_open()) return std::nullopt;
            in.seekg(static_cast<std::streamoff>(index_[mid].offset), std::ios::beg);
            CrdtRecord rec;
            if (read_record(in, rec)) return rec;
            return std::nullopt;
        }
        if (index_[mid].key < key) {
            lo = mid + 1;
        } else {
            hi = mid;
        }
    }
    return std::nullopt;
}

std::vector<CrdtRecord> SSTableReader::scan_all() const {
    std::vector<CrdtRecord> out;
    if (!loaded_) return out;
    std::ifstream in(meta_.path, std::ios::binary);
    if (!in.is_open()) return out;

    out.reserve(index_.size());
    for (const auto& entry : index_) {
        in.seekg(static_cast<std::streamoff>(entry.offset), std::ios::beg);
        CrdtRecord rec;
        if (read_record(in, rec)) {
            out.push_back(std::move(rec));
        }
    }
    return out;
}

} // namespace fluxlsm
