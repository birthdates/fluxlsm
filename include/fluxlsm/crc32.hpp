#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

namespace fluxlsm {

uint32_t crc32(const void* data, size_t len, uint32_t seed = 0);
uint32_t crc32(std::string_view sv, uint32_t seed = 0);
uint64_t fnv1a_64(std::string_view sv);

} // namespace fluxlsm
