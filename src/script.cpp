#include "fluxlsm/script.hpp"

#include <chrono>
#include <fstream>
#include <iomanip>
#include <sstream>
#include <thread>

namespace fluxlsm {

ScriptResult execute_command(LocalCluster& cluster, size_t& active_node, const std::string& raw) {
    ScriptResult res;
    std::istringstream iss(raw);
    std::string cmd;
    if (!(iss >> cmd)) return res;
    if (cmd[0] == '#') return res;

    for (auto& c : cmd) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));

    if (active_node >= cluster.size()) active_node = 0;
    auto& eng = *cluster.node(active_node).engine;

    if (cmd == "PUT") {
        std::string key, val;
        if (!(iss >> key)) {
            res.ok = false;
            res.error = "Usage: PUT <key> <value>";
            return res;
        }
        std::getline(iss >> std::ws, val);
        auto ts = eng.put(key, val);
        res.commands_run = 1;
        res.output.push_back("OK PUT " + key + " @ " + ts.to_string());
    } else if (cmd == "GET") {
        std::string key;
        if (!(iss >> key)) {
            res.ok = false;
            res.error = "Usage: GET <key>";
            return res;
        }
        auto v = eng.get(key);
        res.commands_run = 1;
        if (v.has_value()) {
            res.output.push_back(key + " = " + v->value + " (" + v->ts.to_string() + ")");
        } else {
            res.output.push_back("(nil)");
        }
    } else if (cmd == "DEL" || cmd == "DELETE") {
        std::string key;
        if (!(iss >> key)) {
            res.ok = false;
            res.error = "Usage: DEL <key>";
            return res;
        }
        auto ts = eng.del(key);
        res.commands_run = 1;
        res.output.push_back("OK DEL " + key + " (tombstone @ " + ts.to_string() + ")");
    } else if (cmd == "NODE") {
        size_t idx = 0;
        if (!(iss >> idx) || idx >= cluster.size()) {
            res.ok = false;
            res.error = "Usage: NODE <0.." + std::to_string(cluster.size() - 1) + ">";
            return res;
        }
        active_node = idx;
        res.commands_run = 1;
        res.output.push_back("Switched to node " + std::to_string(idx) + " (" + cluster.node(idx).name + ")");
    } else if (cmd == "FLUSH") {
        bool ok = eng.flush_memtable();
        res.commands_run = 1;
        res.output.push_back(ok ? "Flushed MemTable -> L0 SSTable." : "MemTable is empty.");
    } else if (cmd == "COMPACT") {
        bool ok = eng.compact_if_needed(true);
        res.commands_run = 1;
        res.output.push_back(ok ? "Compaction complete." : "Nothing to compact in L0.");
    } else if (cmd == "SYNC") {
        auto sr = cluster.sync_all();
        res.commands_run = 1;
        std::ostringstream oss;
        oss << "SYNC checked=" << sr.pairs_checked << " diff_buckets=" << sr.buckets_diffed
            << " applied=" << sr.records_applied << " skipped=" << sr.pairs_skipped_partition;
        res.output.push_back(oss.str());
    } else if (cmd == "PARTITION") {
        size_t idx = active_node;
        if (iss >> idx && idx >= cluster.size()) {
            res.ok = false;
            res.error = "Node index out of range.";
            return res;
        }
        cluster.toggle_partition(idx);
        res.commands_run = 1;
        res.output.push_back(cluster.node(idx).name +
                             (cluster.is_partitioned(idx) ? " partitioned." : " healed."));
    } else if (cmd == "MERKLE") {
        auto mt = eng.merkle_tree();
        res.commands_run = 1;
        std::ostringstream oss;
        oss << "Merkle root (" << cluster.node(active_node).name << "): 0x"
            << std::hex << mt.root_hash();
        res.output.push_back(oss.str());
    } else if (cmd == "STATS") {
        auto st = eng.stats();
        res.commands_run = 1;
        std::ostringstream oss;
        oss << "puts=" << st.puts << " gets=" << st.gets << " mem=" << st.memtable_entries
            << " wal_B=" << st.wal_bytes << " ssts=" << st.total_sst_files
            << " compactions=" << st.compactions << " bloom_skips=" << st.bloom_skips;
        res.output.push_back(oss.str());
    } else if (cmd == "UNDO") {
        std::string msg;
        eng.undo(&msg);
        res.commands_run = 1;
        res.output.push_back(msg);
    } else if (cmd == "REDO") {
        std::string msg;
        eng.redo(&msg);
        res.commands_run = 1;
        res.output.push_back(msg);
    } else if (cmd == "SLEEP") {
        int ms = 10;
        iss >> ms;
        std::this_thread::sleep_for(std::chrono::milliseconds(ms));
        res.commands_run = 1;
    } else {
        res.ok = false;
        res.error = "Unknown command: " + cmd + " (try PUT, GET, DEL, NODE, FLUSH, COMPACT, SYNC, PARTITION, MERKLE, STATS, UNDO, REDO)";
    }
    return res;
}

ScriptResult execute_script_file(LocalCluster& cluster, size_t& active_node, const std::string& path) {
    ScriptResult total;
    std::ifstream in(path);
    if (!in.is_open()) {
        total.ok = false;
        total.error = "Could not open script file: " + path;
        return total;
    }
    std::string line;
    while (std::getline(in, line)) {
        auto r = execute_command(cluster, active_node, line);
        total.commands_run += r.commands_run;
        for (const auto& o : r.output) total.output.push_back(o);
        if (!r.ok) {
            total.ok = false;
            total.error = r.error;
            return total;
        }
    }
    return total;
}

} // namespace fluxlsm
