#include "fluxlsm/wal.hpp"

#include "fluxlsm/crc32.hpp"

#include <cstring>
#include <filesystem>
#include <vector>

namespace fluxlsm {

namespace {
constexpr uint32_t kWalMagic = 0x464C5741u; // "FLWA"

template <typename T>
void append_le(std::vector<uint8_t>& buf, T val) {
    const auto* p = reinterpret_cast<const uint8_t*>(&val);
    buf.insert(buf.end(), p, p + sizeof(T));
}

template <typename T>
bool read_le(const uint8_t* data, size_t len, size_t& off, T& out) {
    if (off + sizeof(T) > len) return false;
    std::memcpy(&out, data + off, sizeof(T));
    off += sizeof(T);
    return true;
}
} // namespace

WriteAheadLog::WriteAheadLog(std::string path) : path_(std::move(path)) {
    std::filesystem::path p(path_);
    if (p.has_parent_path()) {
        std::filesystem::create_directories(p.parent_path());
    }
    if (std::filesystem::exists(p)) {
        size_bytes_ = std::filesystem::file_size(p);
    }
    open_append();
}

WriteAheadLog::~WriteAheadLog() {
    if (out_.is_open()) {
        out_.flush();
        out_.close();
    }
}

void WriteAheadLog::open_append() {
    if (out_.is_open()) out_.close();
    out_.open(path_, std::ios::binary | std::ios::app);
}

std::string WriteAheadLog::op_name(WalOp op) {
    switch (op) {
        case WalOp::Put: return "PUT";
        case WalOp::Delete: return "DEL";
        case WalOp::SyncMerge: return "SYNC";
        case WalOp::Checkpoint: return "CKPT";
    }
    return "UNK";
}

uint64_t WriteAheadLog::append(WalOp op, const CrdtRecord& record) {
    uint64_t seq = next_seq_++;
    uint64_t file_offset = size_bytes_;

    std::vector<uint8_t> payload;
    payload.reserve(64 + record.key.size() + record.value.size());

    append_le<uint64_t>(payload, seq);
    append_le<uint8_t>(payload, static_cast<uint8_t>(op));
    append_le<uint8_t>(payload, static_cast<uint8_t>(record.tombstone ? 1 : 0));
    append_le<uint64_t>(payload, record.ts.physical_ms);
    append_le<uint32_t>(payload, record.ts.logical);
    append_le<uint32_t>(payload, record.ts.node_id);
    append_le<uint32_t>(payload, static_cast<uint32_t>(record.key.size()));
    append_le<uint32_t>(payload, static_cast<uint32_t>(record.value.size()));
    payload.insert(payload.end(), record.key.begin(), record.key.end());
    payload.insert(payload.end(), record.value.begin(), record.value.end());

    uint32_t checksum = crc32(payload.data(), payload.size());
    uint32_t payload_len = static_cast<uint32_t>(payload.size());

    std::vector<uint8_t> frame;
    frame.reserve(sizeof(uint32_t) * 3 + payload.size());
    append_le<uint32_t>(frame, kWalMagic);
    append_le<uint32_t>(frame, payload_len);
    append_le<uint32_t>(frame, checksum);
    frame.insert(frame.end(), payload.begin(), payload.end());

    if (!out_.is_open()) open_append();
    out_.write(reinterpret_cast<const char*>(frame.data()), static_cast<std::streamsize>(frame.size()));
    out_.flush();

    size_bytes_ += frame.size();
    entry_count_ += 1;

    WalEntryView view;
    view.seq = seq;
    view.crc = checksum;
    view.crc_ok = true;
    view.op = op;
    view.record = record;
    view.file_offset = file_offset;
    view.frame_bytes = static_cast<uint32_t>(frame.size());

    recent_.push_back(std::move(view));
    if (recent_.size() > kMaxRecent) {
        recent_.erase(recent_.begin());
    }
    return seq;
}

void WriteAheadLog::sync() {
    if (out_.is_open()) {
        out_.flush();
    }
}

std::vector<WalEntryView> WriteAheadLog::recover(bool* had_corrupt_tail) {
    if (had_corrupt_tail) *had_corrupt_tail = false;
    std::vector<WalEntryView> entries;
    recent_.clear();
    entry_count_ = 0;

    std::ifstream in(path_, std::ios::binary);
    if (!in.is_open()) {
        size_bytes_ = 0;
        next_seq_ = 1;
        return entries;
    }

    in.seekg(0, std::ios::end);
    auto file_len = static_cast<size_t>(in.tellg());
    in.seekg(0, std::ios::beg);
    size_bytes_ = file_len;

    if (file_len == 0) {
        next_seq_ = 1;
        return entries;
    }

    std::vector<uint8_t> buf(file_len);
    in.read(reinterpret_cast<char*>(buf.data()), static_cast<std::streamsize>(file_len));

    size_t off = 0;
    uint64_t max_seq = 0;

    while (off + 12 <= buf.size()) {
        uint64_t frame_off = off;
        uint32_t magic = 0, payload_len = 0, expected_crc = 0;
        read_le(buf.data(), buf.size(), off, magic);
        read_le(buf.data(), buf.size(), off, payload_len);
        read_le(buf.data(), buf.size(), off, expected_crc);

        if (magic != kWalMagic || off + payload_len > buf.size()) {
            if (had_corrupt_tail) *had_corrupt_tail = true;
            break;
        }

        const uint8_t* pdata = buf.data() + off;
        uint32_t actual_crc = crc32(pdata, payload_len);
        off += payload_len;

        if (actual_crc != expected_crc) {
            if (had_corrupt_tail) *had_corrupt_tail = true;
            break;
        }

        size_t po = 0;
        WalEntryView view;
        uint8_t op_byte = 0, tomb_byte = 0;
        uint32_t klen = 0, vlen = 0;
        if (!read_le(pdata, payload_len, po, view.seq) ||
            !read_le(pdata, payload_len, po, op_byte) ||
            !read_le(pdata, payload_len, po, tomb_byte) ||
            !read_le(pdata, payload_len, po, view.record.ts.physical_ms) ||
            !read_le(pdata, payload_len, po, view.record.ts.logical) ||
            !read_le(pdata, payload_len, po, view.record.ts.node_id) ||
            !read_le(pdata, payload_len, po, klen) ||
            !read_le(pdata, payload_len, po, vlen) ||
            po + klen + vlen > payload_len) {
            if (had_corrupt_tail) *had_corrupt_tail = true;
            break;
        }

        view.op = static_cast<WalOp>(op_byte);
        view.record.tombstone = (tomb_byte != 0);
        view.record.key.assign(reinterpret_cast<const char*>(pdata + po), klen);
        po += klen;
        view.record.value.assign(reinterpret_cast<const char*>(pdata + po), vlen);
        view.crc = actual_crc;
        view.crc_ok = true;
        view.file_offset = frame_off;
        view.frame_bytes = 12 + payload_len;

        if (view.seq > max_seq) max_seq = view.seq;
        entries.push_back(view);
        recent_.push_back(view);
        if (recent_.size() > kMaxRecent) {
            recent_.erase(recent_.begin());
        }
    }

    entry_count_ = entries.size();
    next_seq_ = max_seq + 1;
    return entries;
}

void WriteAheadLog::reset() {
    if (out_.is_open()) out_.close();
    std::ofstream trunc(path_, std::ios::binary | std::ios::trunc);
    trunc.close();
    size_bytes_ = 0;
    entry_count_ = 0;
    recent_.clear();
    open_append();
}

} // namespace fluxlsm
