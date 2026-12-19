#include "fluxlsm/cluster.hpp"
#include "fluxlsm/lsm_engine.hpp"

#include <chrono>
#include <filesystem>
#include <iomanip>
#include <iostream>

namespace fs = std::filesystem;

int main() {
    auto dir = (fs::temp_directory_path() / "fluxlsm_bench").string();
    fs::remove_all(dir);

    constexpr int kOps = 5000;
    fluxlsm::EngineOptions opts;
    opts.data_dir = dir;
    opts.node_id = 1;
    opts.memtable_flush_bytes = 64 * 1024;
    opts.l0_compaction_trigger = 4;
    opts.auto_compact = true;

    fluxlsm::LsmEngine eng(opts);

    // 1. Sequential WAL + MemTable + Auto-Compaction write benchmark
    auto t0 = std::chrono::steady_clock::now();
    for (int i = 0; i < kOps; ++i) {
        eng.put("bench:key:" + std::to_string(i), "payload-value-0123456789abcdef", false);
    }
    eng.flush_memtable();
    auto t1 = std::chrono::steady_clock::now();
    double write_ms = std::chrono::duration<double, std::milli>(t1 - t0).count();
    double write_ops_sec = kOps / (write_ms / 1000.0);

    // 2. Point GET benchmark (mix of hits)
    auto t2 = std::chrono::steady_clock::now();
    int hits = 0;
    for (int i = 0; i < kOps; ++i) {
        if (eng.get("bench:key:" + std::to_string(i)).has_value()) hits++;
    }
    auto t3 = std::chrono::steady_clock::now();
    double read_ms = std::chrono::duration<double, std::milli>(t3 - t2).count();
    double read_ops_sec = kOps / (read_ms / 1000.0);

    // 3. Bloom filter negative lookup benchmark
    auto t4 = std::chrono::steady_clock::now();
    int misses = 0;
    for (int i = 0; i < kOps; ++i) {
        if (!eng.get("missing:key:" + std::to_string(i)).has_value()) misses++;
    }
    auto t5 = std::chrono::steady_clock::now();
    double miss_ms = std::chrono::duration<double, std::milli>(t5 - t4).count();
    double miss_ops_sec = kOps / (miss_ms / 1000.0);

    auto st = eng.stats();
    std::cout << "FluxLSM Benchmark (" << kOps << " keys)\n";
    std::cout << "------------------------------------------------\n";
    std::cout << std::fixed << std::setprecision(1);
    std::cout << "Writes (WAL+SST+Compact): " << write_ms << " ms  (" << write_ops_sec << " ops/sec)\n";
    std::cout << "Point GET (hits=" << hits << "):     " << read_ms << " ms  (" << read_ops_sec << " ops/sec)\n";
    std::cout << "Negative GET (miss=" << misses << "): " << miss_ms << " ms  (" << miss_ops_sec << " ops/sec)\n";
    std::cout << "Flushes: " << st.flushes << " | Compactions: " << st.compactions
              << " | SST files: " << st.total_sst_files
              << " | Bloom skips: " << st.bloom_skips << "\n";

    fs::remove_all(dir);
    return 0;
}
