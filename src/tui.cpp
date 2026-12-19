#include "fluxlsm/tui.hpp"
#include "fluxlsm/script.hpp"

#include <algorithm>
#include <iomanip>
#include <iostream>
#include <sstream>

#ifdef _WIN32
#include <conio.h>
#else
#include <sys/ioctl.h>
#include <termios.h>
#include <unistd.h>
#endif

namespace fluxlsm {

namespace {

std::string bar(double ratio, int width, const ThemePalette& th) {
    if (ratio < 0.0) ratio = 0.0;
    if (ratio > 1.0) ratio = 1.0;
    int filled = static_cast<int>(ratio * width + 0.5);
    std::string out;
    out += th.accent;
    for (int i = 0; i < filled; ++i) out += th.bar_fill;
    out += th.muted;
    for (int i = filled; i < width; ++i) out += th.bar_empty;
    out += th.reset;
    return out;
}

std::string hline(int width, const ThemePalette& th) {
    std::string out = th.border;
    for (int i = 0; i < width; ++i) out += "─";
    out += th.reset;
    return out;
}

std::string truncate(const std::string& s, size_t max_len) {
    if (s.size() <= max_len) return s;
    if (max_len <= 3) return s.substr(0, max_len);
    return s.substr(0, max_len - 3) + "...";
}

#ifndef _WIN32
class RawTerminalGuard {
public:
    RawTerminalGuard() {
        if (isatty(STDIN_FILENO)) {
            tcgetattr(STDIN_FILENO, &orig_);
            termios raw = orig_;
            raw.c_lflag &= static_cast<tcflag_t>(~(ECHO | ICANON));
            raw.c_cc[VMIN] = 1;
            raw.c_cc[VTIME] = 0;
            tcsetattr(STDIN_FILENO, TCSAFLUSH, &raw);
            active_ = true;
            std::cout << "\033[?25l" << std::flush;
        }
    }
    ~RawTerminalGuard() {
        if (active_) {
            tcsetattr(STDIN_FILENO, TCSAFLUSH, &orig_);
            std::cout << "\033[?25h" << std::flush;
        }
    }
private:
    termios orig_{};
    bool active_ = false;
};

int read_key() {
    unsigned char ch = 0;
    ssize_t n = read(STDIN_FILENO, &ch, 1);
    return n == 1 ? static_cast<int>(ch) : -1;
}

int term_width() {
    struct winsize ws{};
    if (ioctl(STDOUT_FILENO, TIOCGWINSZ, &ws) == 0 && ws.ws_col >= 60) {
        return static_cast<int>(ws.ws_col);
    }
    return 104;
}
#else
class RawTerminalGuard {};
int read_key() { return _getch(); }
int term_width() { return 104; }
#endif

} // namespace

TuiApp::TuiApp(LocalCluster& cluster, AppConfig& config, const std::string& config_path)
    : cluster_(cluster), config_(config), config_path_(config_path) {
    console_log_.push_back("FluxLSM interactive console ready. Type commands like:");
    console_log_.push_back("  PUT user:bob online   |   GET user:bob   |   SYNC   |   COMPACT");
}

std::string TuiApp::render_header(int width, const ThemePalette& th) const {
    std::ostringstream oss;
    const auto& node = cluster_.node(active_node_);
    oss << th.header_bg << th.bold << th.accent << " ⚡ FluxLSM v0.1.0 " << th.reset
        << th.header_bg << th.muted << " │ " << th.fg << "LSM-Tree + CRDT Sync Visualizer"
        << th.muted << " │ Node: " << th.accent2 << node.name
        << (node.partitioned ? (th.err + " [PARTITIONED]") : (th.ok + " [ONLINE]"))
        << th.muted << " │ Theme: " << th.warn << get_theme(config_.theme).name
        << th.reset << "\n";

    // Tab bar
    const char* tabs[5] = {"1:Dashboard", "2:LSM Levels", "3:WAL Stream", "4:Sync & CRDT", "5:Console"};
    oss << " ";
    for (int i = 0; i < 5; ++i) {
        if (static_cast<int>(tab_) == i) {
            oss << th.bold << th.accent << "[" << tabs[i] << "]" << th.reset << " ";
        } else {
            oss << th.muted << " " << tabs[i] << " " << th.reset << " ";
        }
    }
    oss << "\n" << hline(width, th) << "\n";
    return oss.str();
}

std::string TuiApp::render_dashboard(int width, const ThemePalette& th) const {
    const auto& node = cluster_.node(active_node_);
    const auto& eng = *node.engine;
    auto st = eng.stats();
    auto metas = eng.level_metas();
    auto ch = eng.compaction_history();
    auto sr = cluster_.last_sync();

    std::ostringstream oss;
    double mem_ratio = eng.options().memtable_flush_bytes > 0
                           ? static_cast<double>(st.memtable_bytes) / static_cast<double>(eng.options().memtable_flush_bytes)
                           : 0.0;

    oss << th.bold << th.accent2 << "  ACTIVE NODE TELEMETRY" << th.reset
        << th.muted << "  (HLC: " << eng.clock_now().to_string() << ")" << th.reset << "\n";
    oss << "  MemTable  " << bar(mem_ratio, 26, th) << "  "
        << st.memtable_bytes << "/" << eng.options().memtable_flush_bytes << " B ("
        << st.memtable_entries << " keys)\n";
    oss << "  WAL       " << th.ok << st.wal_bytes << " B" << th.reset
        << "  │  " << st.wal_entries << " frames  │  CRC32 verified\n";
    oss << "  SSTables  " << th.accent << st.total_sst_files << " files" << th.reset
        << "  │  " << st.total_sst_bytes << " B on disk  │  Flushes: " << st.flushes
        << "  │  Compactions: " << st.compactions << "\n";
    oss << "  Ops       PUT=" << st.puts << "  DEL=" << st.deletes << "  GET=" << st.gets
        << "  │  Bloom skips: " << th.ok << st.bloom_skips << th.reset
        << "  │  LWW conflicts: " << th.warn << st.conflicts_resolved << th.reset << "\n";
    oss << "  Undo/Redo " << eng.undo_depth() << " / " << eng.redo_depth()
        << "  │  Auto-compact: " << (eng.auto_compact() ? (th.ok + "ON") : (th.warn + "OFF")) << th.reset << "\n";
    oss << hline(width, th) << "\n";

    oss << th.bold << th.accent2 << "  LSM TREE LEVELS (LIVE COMPACTION LAYOUT)" << th.reset << "\n";
    for (size_t i = 0; i < metas.size(); ++i) {
        size_t count = metas[i].size();
        uint64_t bytes = 0;
        for (const auto& m : metas[i]) bytes += m.file_size_bytes;
        double fill = std::min(1.0, static_cast<double>(count) / (i == 0 ? 3.0 : static_cast<double>(4 * (1u << i))));
        oss << "  L" << i << "  " << bar(fill, 20, th) << "  "
            << std::setw(2) << count << " SST  │  " << std::setw(6) << bytes << " B  ";
        for (size_t j = 0; j < std::min<size_t>(count, 4); ++j) {
            oss << th.accent2 << "[#" << metas[i][j].id << ":" << metas[i][j].entry_count << "k]" << th.reset << " ";
        }
        oss << "\n";
    }
    oss << hline(width, th) << "\n";

    oss << th.bold << th.accent2 << "  LOCAL-FIRST REPLICA CLUSTER" << th.reset
        << th.muted << "  (last sync: diff=" << sr.buckets_diffed << " buckets, applied=" << sr.records_applied << ")" << th.reset << "\n";
    for (size_t i = 0; i < cluster_.size(); ++i) {
        const auto& n = cluster_.node(i);
        auto mt = n.engine->merkle_tree();
        oss << (i == active_node_ ? (th.accent + " ▸ ") : "   ")
            << th.bold << std::left << std::setw(10) << n.name << th.reset
            << th.muted << std::setw(14) << n.region << th.reset
            << (n.partitioned ? (th.err + "PARTITIONED ") : (th.ok + "ONLINE      "))
            << th.reset << "  Merkle=" << th.accent2 << "0x" << std::hex << mt.root_hash() << std::dec << th.reset << "\n";
    }

    if (!ch.empty()) {
        oss << hline(width, th) << "\n";
        const auto& last = ch.back();
        oss << th.muted << "  Latest Compaction #" << last.id << ": L" << last.from_level
            << " -> L" << last.to_level << " | in=" << last.input_files << " out=" << last.output_files
            << " | entries " << last.input_entries << "->" << last.output_entries
            << " | tombs_gc=" << last.tombstones_dropped
            << " | " << std::fixed << std::setprecision(2) << last.duration_ms << "ms" << th.reset << "\n";
    }
    return oss.str();
}

std::string TuiApp::render_levels(int width, const ThemePalette& th) const {
    const auto& eng = *cluster_.node(active_node_).engine;
    auto metas = eng.level_metas();
    auto ch = eng.compaction_history();
    std::ostringstream oss;
    oss << th.bold << th.accent2 << "  SSTABLE LEVEL INSPECTOR — " << cluster_.node(active_node_).name << th.reset << "\n";
    for (size_t lvl = 0; lvl < metas.size(); ++lvl) {
        oss << "\n  " << th.bold << th.accent << "Level L" << lvl << th.reset
            << th.muted << " (" << metas[lvl].size() << " files)" << th.reset << "\n";
        if (metas[lvl].empty()) {
            oss << th.muted << "    (empty)\n" << th.reset;
        }
        for (const auto& m : metas[lvl]) {
            oss << "    SST #" << std::setw(4) << m.id
                << "  │  " << std::setw(4) << m.entry_count << " entries"
                << "  │  " << std::setw(2) << m.tombstone_count << " tombs"
                << "  │  " << std::setw(6) << m.file_size_bytes << " B"
                << "  │  [" << truncate(m.min_key, 18) << " .. " << truncate(m.max_key, 18) << "]\n";
        }
    }
    oss << "\n" << hline(width, th) << "\n";
    oss << th.bold << th.accent2 << "  COMPACTION HISTORY" << th.reset << "\n";
    if (ch.empty()) {
        oss << th.muted << "    No compactions yet. Press 'w' to write a burst or 'c' to compact.\n" << th.reset;
    } else {
        size_t start = ch.size() > 6 ? ch.size() - 6 : 0;
        for (size_t i = start; i < ch.size(); ++i) {
            const auto& e = ch[i];
            oss << "    [" << e.timestamp << "] #" << e.id << " L" << e.from_level << "→L" << e.to_level
                << "  files " << e.input_files << "→" << e.output_files
                << "  keys " << e.input_entries << "→" << e.output_entries
                << "  lww_resolved=" << e.lww_conflicts_resolved
                << "  gc=" << e.tombstones_dropped
                << "  (" << std::fixed << std::setprecision(2) << e.duration_ms << "ms)\n";
        }
    }
    return oss.str();
}

std::string TuiApp::render_wal(int width, const ThemePalette& th) const {
    const auto& eng = *cluster_.node(active_node_).engine;
    auto entries = eng.recent_wal();
    std::ostringstream oss;
    oss << th.bold << th.accent2 << "  WRITE-AHEAD LOG (WAL) FRAME STREAM — " << cluster_.node(active_node_).name << th.reset << "\n";
    oss << th.muted << "  Format: [MAGIC:4][LEN:4][CRC32:4][SEQ:8][OP:1][TOMB:1][HLC:16][KEY][VAL]\n" << th.reset;
    oss << hline(width, th) << "\n";
    if (entries.empty()) {
        oss << th.muted << "  WAL is clean (flushed to SSTable). Press 'w' to append live frames.\n" << th.reset;
        return oss.str();
    }
    size_t start = entries.size() > 14 ? entries.size() - 14 : 0;
    for (size_t i = start; i < entries.size(); ++i) {
        const auto& e = entries[i];
        std::string op_col = (e.op == WalOp::Delete) ? th.err : (e.op == WalOp::SyncMerge ? th.accent2 : th.ok);
        oss << "  seq=" << std::setw(4) << e.seq
            << "  off=0x" << std::hex << std::setw(4) << std::setfill('0') << e.file_offset << std::dec << std::setfill(' ')
            << "  " << op_col << std::setw(4) << WriteAheadLog::op_name(e.op) << th.reset
            << "  crc=" << th.ok << "0x" << std::hex << std::setw(8) << std::setfill('0') << e.crc << std::dec << std::setfill(' ') << th.reset
            << "  " << th.bold << truncate(e.record.key, 22) << th.reset
            << " = " << truncate(e.record.tombstone ? "<tombstone>" : e.record.value, 28) << "\n";
    }
    return oss.str();
}

std::string TuiApp::render_sync(int width, const ThemePalette& th) const {
    std::ostringstream oss;
    oss << th.bold << th.accent2 << "  MERKLE ANTI-ENTROPY & LWW-CRDT REPLICA SYNC" << th.reset << "\n";
    oss << hline(width, th) << "\n";

    auto mt0 = cluster_.node(0).engine->merkle_tree();
    for (size_t i = 0; i < cluster_.size(); ++i) {
        const auto& n = cluster_.node(i);
        auto mt = n.engine->merkle_tree();
        auto diffs = mt0.diff_buckets(mt);
        oss << "  " << th.bold << std::setw(10) << n.name << th.reset
            << " " << (n.partitioned ? (th.err + "[PART]") : (th.ok + "[SYNC]")) << th.reset
            << "  root=0x" << std::hex << mt.root_hash() << std::dec
            << "  diff_vs_nyc=" << (diffs.empty() ? th.ok : th.warn) << diffs.size() << th.reset
            << "  keys=" << n.engine->scan_all().size() << "\n";

        // Visualize the 16 Merkle buckets
        oss << "    buckets: ";
        for (size_t b = 0; b < mt.num_buckets(); ++b) {
            bool same = (mt.bucket_hashes()[b] == mt0.bucket_hashes()[b]);
            oss << (same ? th.ok : th.warn) << (same ? "▪" : "◆") << th.reset;
        }
        oss << "\n";
    }

    oss << hline(width, th) << "\n";
    oss << th.bold << th.accent2 << "  CLUSTER EVENT LOG" << th.reset << "\n";
    const auto& evs = cluster_.event_log();
    size_t start = evs.size() > 8 ? evs.size() - 8 : 0;
    for (size_t i = start; i < evs.size(); ++i) {
        oss << "  " << th.muted << "• " << th.fg << evs[i] << th.reset << "\n";
    }
    return oss.str();
}

std::string TuiApp::render_console(int width, const ThemePalette& th) const {
    std::ostringstream oss;
    oss << th.bold << th.accent2 << "  INTERACTIVE COMMAND CONSOLE" << th.reset
        << th.muted << "  (press ':' or '/' to type a command)" << th.reset << "\n";
    oss << hline(width, th) << "\n";
    size_t start = console_log_.size() > 14 ? console_log_.size() - 14 : 0;
    for (size_t i = start; i < console_log_.size(); ++i) {
        oss << "  " << console_log_[i] << "\n";
    }
    if (input_mode_) {
        oss << "\n  " << th.accent << "> " << th.fg << input_buf_ << "_" << th.reset << "\n";
    }
    return oss.str();
}

std::string TuiApp::render_help_overlay(int width, const ThemePalette& th) const {
    std::ostringstream oss;
    oss << th.bold << th.accent << "  KEYBOARD SHORTCUTS & HELP" << th.reset << "\n";
    oss << hline(width, th) << "\n";
    oss << "  1-5       Switch view tab (Dashboard, LSM Levels, WAL Stream, Sync, Console)\n";
    oss << "  n         Cycle active replica node (edge-nyc → edge-fra → edge-hnd)\n";
    oss << "  w         Write burst of 12 CRDT keys to active node (triggers flush/compaction)\n";
    oss << "  f         Flush MemTable to L0 SSTable\n";
    oss << "  c         Force L0 → L1 leveled compaction\n";
    oss << "  s         Run Merkle anti-entropy sync across connected replicas\n";
    oss << "  p         Toggle network partition on active node\n";
    oss << "  u / r     Undo / Redo last local mutation\n";
    oss << "  t         Cycle color theme (catppuccin / dracula / nord / solarized / mono)\n";
    oss << "  :         Enter command prompt (PUT/GET/DEL/SYNC/COMPACT/MERKLE/STATS)\n";
    oss << "  ?         Toggle this help overlay\n";
    oss << "  q         Quit FluxLSM\n";
    return oss.str();
}

std::string TuiApp::render_footer(int width, const ThemePalette& th) const {
    std::ostringstream oss;
    oss << hline(width, th) << "\n";
    oss << " " << th.accent2 << status_msg_ << th.reset << "\n";
    oss << th.muted << " [1-5]Tab [n]Node [w]Write [f]Flush [c]Compact [s]Sync [p]Partition [u/r]Undo/Redo [t]Theme [?]Help [q]Quit" << th.reset << "\n";
    return oss.str();
}

std::string TuiApp::render_frame(int width, int /*height*/) const {
    ThemePalette th = get_theme(config_.theme);
    std::ostringstream oss;
    oss << render_header(width, th);
    if (show_help_) {
        oss << render_help_overlay(width, th);
    } else {
        switch (tab_) {
            case ViewTab::Dashboard: oss << render_dashboard(width, th); break;
            case ViewTab::Levels: oss << render_levels(width, th); break;
            case ViewTab::Wal: oss << render_wal(width, th); break;
            case ViewTab::Sync: oss << render_sync(width, th); break;
            case ViewTab::Console: oss << render_console(width, th); break;
        }
    }
    oss << render_footer(width, th);
    return oss.str();
}

void TuiApp::write_random_burst(size_t count) {
    auto& eng = *cluster_.node(active_node_).engine;
    for (size_t i = 0; i < count; ++i) {
        std::ostringstream k, v;
        k << "burst:" << cluster_.node(active_node_).name << ":" << std::setw(4) << std::setfill('0') << burst_seq_++;
        v << "{\"v\":" << (burst_seq_ * 7 % 997) << ",\"node\":\"" << cluster_.node(active_node_).name << "\"}";
        eng.put(k.str(), v.str());
    }
    status_msg_ = "Wrote " + std::to_string(count) + " CRDT keys to " + cluster_.node(active_node_).name;
}

void TuiApp::handle_key(int ch) {
    if (input_mode_) {
        if (ch == '\r' || ch == '\n') {
            auto r = execute_command(cluster_, active_node_, input_buf_);
            console_log_.push_back("> " + input_buf_);
            for (const auto& o : r.output) console_log_.push_back("  " + o);
            if (!r.ok) {
                console_log_.push_back("  ERR: " + r.error);
                status_msg_ = r.error;
            } else if (!r.output.empty()) {
                status_msg_ = r.output.back();
            }
            input_buf_.clear();
            input_mode_ = false;
        } else if (ch == 27) { // ESC
            input_buf_.clear();
            input_mode_ = false;
        } else if (ch == 127 || ch == 8) {
            if (!input_buf_.empty()) input_buf_.pop_back();
        } else if (ch >= 32 && ch < 127) {
            input_buf_.push_back(static_cast<char>(ch));
        }
        return;
    }

    switch (ch) {
        case 'q': case 'Q': running_ = false; break;
        case '?': show_help_ = !show_help_; break;
        case '1': show_help_ = false; tab_ = ViewTab::Dashboard; break;
        case '2': show_help_ = false; tab_ = ViewTab::Levels; break;
        case '3': show_help_ = false; tab_ = ViewTab::Wal; break;
        case '4': show_help_ = false; tab_ = ViewTab::Sync; break;
        case '5': show_help_ = false; tab_ = ViewTab::Console; break;
        case 'n': case 'N':
            active_node_ = (active_node_ + 1) % cluster_.size();
            status_msg_ = "Active node: " + cluster_.node(active_node_).name;
            break;
        case 'w': case 'W':
            write_random_burst(12);
            break;
        case 'f': case 'F':
            status_msg_ = cluster_.node(active_node_).engine->flush_memtable()
                              ? "Flushed MemTable -> L0 SSTable."
                              : "MemTable is empty.";
            break;
        case 'c': case 'C':
            status_msg_ = cluster_.node(active_node_).engine->compact_if_needed(true)
                              ? "Compaction complete (L0 -> L1)."
                              : "Nothing to compact in L0.";
            break;
        case 's': case 'S': {
            auto sr = cluster_.sync_all();
            status_msg_ = "Synced: diff_buckets=" + std::to_string(sr.buckets_diffed) +
                          " applied=" + std::to_string(sr.records_applied) +
                          " skipped=" + std::to_string(sr.pairs_skipped_partition);
            break;
        }
        case 'p': case 'P':
            cluster_.toggle_partition(active_node_);
            status_msg_ = cluster_.node(active_node_).name +
                          (cluster_.is_partitioned(active_node_) ? " partitioned." : " healed.");
            break;
        case 'u': case 'U': {
            std::string msg;
            cluster_.node(active_node_).engine->undo(&msg);
            status_msg_ = msg;
            break;
        }
        case 'r': case 'R': {
            std::string msg;
            cluster_.node(active_node_).engine->redo(&msg);
            status_msg_ = msg;
            break;
        }
        case 't': case 'T':
            config_.theme = next_theme(config_.theme);
            config_.save(config_path_);
            status_msg_ = "Theme: " + get_theme(config_.theme).name;
            break;
        case ':': case '/':
            tab_ = ViewTab::Console;
            input_mode_ = true;
            input_buf_.clear();
            break;
        default: break;
    }
}

int TuiApp::run() {
    RawTerminalGuard guard;
    while (running_) {
        std::cout << "\033[2J\033[H" << render_frame(term_width(), 30) << std::flush;
        int ch = read_key();
        if (ch < 0) break;
        handle_key(ch);
    }
    return 0;
}

} // namespace fluxlsm
