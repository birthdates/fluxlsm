#pragma once

#include "fluxlsm/hlc.hpp"

#include <cstdint>
#include <fstream>
#include <string>
#include <vector>

namespace fluxlsm {

enum class WalOp : uint8_t {
    Put = 1,
    Delete = 2,
    SyncMerge = 3,
    Checkpoint = 4,
};

struct WalEntryView {
    uint64_t seq = 0;
    uint32_t crc = 0;
    bool crc_ok = true;
    WalOp op = WalOp::Put;
    CrdtRecord record;
    uint64_t file_offset = 0;
    uint32_t frame_bytes = 0;
};

class WriteAheadLog {
public:
    explicit WriteAheadLog(std::string path);
    ~WriteAheadLog();

    WriteAheadLog(const WriteAheadLog&) = delete;
    WriteAheadLog& operator=(const WriteAheadLog&) = delete;

    // Append a record and return the assigned sequence number.
    uint64_t append(WalOp op, const CrdtRecord& record);

    // Flush stream to disk.
    void sync();

    // Replay all valid entries from the WAL file on disk.
    // Stops cleanly if a truncated/corrupt tail is detected.
    std::vector<WalEntryView> recover(bool* had_corrupt_tail = nullptr);

    // Truncate WAL after a memtable flush / checkpoint.
    void reset();

    const std::string& path() const { return path_; }
    uint64_t size_bytes() const { return size_bytes_; }
    uint64_t entry_count() const { return entry_count_; }
    uint64_t last_seq() const { return next_seq_ > 0 ? next_seq_ - 1 : 0; }
    const std::vector<WalEntryView>& recent_entries() const { return recent_; }

    static std::string op_name(WalOp op);

private:
    void open_append();

    std::string path_;
    std::ofstream out_;
    uint64_t next_seq_ = 1;
    uint64_t size_bytes_ = 0;
    uint64_t entry_count_ = 0;
    std::vector<WalEntryView> recent_;
    static constexpr size_t kMaxRecent = 64;
};

} // namespace fluxlsm
