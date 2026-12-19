#include "fluxlsm/crc32.hpp"

namespace fluxlsm {

namespace {
constexpr uint32_t kPoly = 0xEDB88320u;

struct CrcTable {
    uint32_t table[256]{};
    constexpr CrcTable() {
        for (uint32_t i = 0; i < 256; ++i) {
            uint32_t c = i;
            for (int j = 0; j < 8; ++j) {
                c = (c & 1u) ? (kPoly ^ (c >> 1)) : (c >> 1);
            }
            table[i] = c;
        }
    }
};

constexpr CrcTable kTable{};
} // namespace

uint32_t crc32(const void* data, size_t len, uint32_t seed) {
    const auto* bytes = static_cast<const uint8_t*>(data);
    uint32_t crc = ~seed;
    for (size_t i = 0; i < len; ++i) {
        crc = kTable.table[(crc ^ bytes[i]) & 0xFFu] ^ (crc >> 8);
    }
    return ~crc;
}

uint32_t crc32(std::string_view sv, uint32_t seed) {
    return crc32(sv.data(), sv.size(), seed);
}

uint64_t fnv1a_64(std::string_view sv) {
    uint64_t hash = 14695981039346656037ULL;
    for (char ch : sv) {
        hash ^= static_cast<uint8_t>(ch);
        hash *= 1099511628211ULL;
    }
    return hash;
}

} // namespace fluxlsm
