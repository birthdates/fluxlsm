#include "fluxlsm/cluster.hpp"
#include "fluxlsm/crc32.hpp"
#include "fluxlsm/hlc.hpp"
#include "fluxlsm/lsm_engine.hpp"
#include "fluxlsm/merkle.hpp"
#include "fluxlsm/script.hpp"
#include "fluxlsm/sstable.hpp"
#include "fluxlsm/wal.hpp"

#include <cassert>
#include <filesystem>
#include <iostream>
#include <string>

namespace fs = std::filesystem;

static int g_passed = 0;

#define CHECK(cond)                                                                                \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            std::cerr << "FAIL: " << #cond << " at " << __FILE__ << ":" << __LINE__ << "\n";       \
            std::exit(1);                                                                          \
        }                                                                                          \
    } while (0)

#define RUN_TEST(fn)                                                                               \
    do {                                                                                           \
        fn();                                                                                      \
        g_passed++;                                                                                \
        std::cout << "  [PASS] " << #fn << "\n";                                                   \
    } while (0)

static std::string make_temp_dir(const std::string& name) {
    auto p = fs::temp_directory_path() / ("fluxlsm_test_" + name);
    fs::remove_all(p);
    fs::create_directories(p);
    return p.string();
}

void test_crc32_and_hash() {
    uint32_t c1 = fluxlsm::crc32("hello world");
    uint32_t c2 = fluxlsm::crc32("hello world");
    uint32_t c3 = fluxlsm::crc32("hello worlD");
    CHECK(c1 == c2);
    CHECK(c1 != c3);
    CHECK(fluxlsm::fnv1a_64("a") != fluxlsm::fnv1a_64("b"));
}

void test_hlc_monotonic_and_receive() {
    fluxlsm::HybridLogicalClock a(1);
    fluxlsm::HybridLogicalClock b(2);

    auto t1 = a.tick();
    auto t2 = a.tick();
    CHECK(t2 > t1);

    auto t3 = b.receive(t2);
    CHECK(t3 > t2);

    auto parsed = fluxlsm::HlcTimestamp::parse(t3.to_string());
    CHECK(parsed == t3);
}

void test_wal_append_and_recover() {
    std::string dir = make_temp_dir("wal");
    std::string path = dir + "/test.wal";
    {
        fluxlsm::WriteAheadLog wal(path);
        fluxlsm::CrdtRecord r1{"k1", "v1", false, {1000, 1, 1}};
        fluxlsm::CrdtRecord r2{"k2", "v2", false, {1000, 2, 1}};
        fluxlsm::CrdtRecord r3{"k1", "", true, {1000, 3, 1}};
        CHECK(wal.append(fluxlsm::WalOp::Put, r1) == 1);
        CHECK(wal.append(fluxlsm::WalOp::Put, r2) == 2);
        CHECK(wal.append(fluxlsm::WalOp::Delete, r3) == 3);
        wal.sync();
    }
    {
        fluxlsm::WriteAheadLog wal(path);
        bool corrupt = false;
        auto entries = wal.recover(&corrupt);
        CHECK(!corrupt);
        CHECK(entries.size() == 3);
        CHECK(entries[0].record.key == "k1");
        CHECK(entries[0].record.value == "v1");
        CHECK(entries[2].record.tombstone == true);
    }
    fs::remove_all(dir);
}

void test_bloom_and_sstable() {
    std::string dir = make_temp_dir("sst");
    std::string path = dir + "/L0_000001.sst";
    std::vector<fluxlsm::CrdtRecord> recs = {
        {"alpha", "1", false, {10, 1, 1}},
        {"beta", "2", false, {10, 2, 1}},
        {"gamma", "3", false, {10, 3, 1}},
    };
    auto meta = fluxlsm::SSTableWriter::write(path, 1, 0, recs, 3);
    CHECK(meta.entry_count == 3);
    CHECK(meta.min_key == "alpha");
    CHECK(meta.max_key == "gamma");

    fluxlsm::SSTableReader reader(meta);
    CHECK(reader.load_metadata());
    auto g = reader.get("beta");
    CHECK(g.has_value());
    CHECK(g->value == "2");
    CHECK(!reader.get("missing").has_value());
    fs::remove_all(dir);
}

void test_lsm_put_get_del_flush_compact() {
    std::string dir = make_temp_dir("lsm");
    fluxlsm::EngineOptions opts;
    opts.data_dir = dir;
    opts.node_id = 1;
    opts.memtable_flush_bytes = 512;
    opts.l0_compaction_trigger = 2;
    opts.auto_compact = true;

    {
        fluxlsm::LsmEngine eng(opts);
        for (int i = 0; i < 40; ++i) {
            eng.put("key:" + std::to_string(i), "val:" + std::to_string(i));
        }
        eng.flush_memtable();
        eng.compact_if_needed(true);

        auto v10 = eng.get("key:10");
        CHECK(v10.has_value());
        CHECK(v10->value == "val:10");

        eng.del("key:10");
        CHECK(!eng.get("key:10").has_value());

        std::string msg;
        CHECK(eng.undo(&msg));
        CHECK(eng.get("key:10").has_value());
        CHECK(eng.redo(&msg));
        CHECK(!eng.get("key:10").has_value());

        auto st = eng.stats();
        CHECK(st.compactions >= 1);
    }
    fs::remove_all(dir);
}

void test_merkle_and_cluster_sync() {
    std::string dir = make_temp_dir("cluster");
    {
        fluxlsm::LocalCluster cluster(dir, 2048);

        cluster.node(0).engine->put("shared", "from-nyc");
        cluster.node(1).engine->put("only-fra", "bonjour");
        cluster.node(2).engine->put("only-hnd", "konnichiwa");
        cluster.toggle_partition(2);

        auto r1 = cluster.sync_all();
        CHECK(r1.pairs_checked == 1);
        CHECK(r1.pairs_skipped_partition >= 1);
        CHECK(cluster.node(0).engine->get("only-fra").has_value());
        CHECK(!cluster.node(0).engine->get("only-hnd").has_value());

        // Heal partition and sync again -> all converge.
        cluster.toggle_partition(2);
        cluster.sync_all();
        CHECK(cluster.node(0).engine->get("only-hnd").has_value());
        CHECK(cluster.node(2).engine->get("only-fra").has_value());
        CHECK(cluster.node(0).engine->merkle_tree().root_hash() ==
              cluster.node(1).engine->merkle_tree().root_hash());
        CHECK(cluster.node(1).engine->merkle_tree().root_hash() ==
              cluster.node(2).engine->merkle_tree().root_hash());
    }
    fs::remove_all(dir);
}

void test_script_commands() {
    std::string dir = make_temp_dir("script");
    {
        fluxlsm::LocalCluster cluster(dir, 2048);
        size_t active = 0;
        CHECK(fluxlsm::execute_command(cluster, active, "PUT foo bar baz").ok);
        auto g = fluxlsm::execute_command(cluster, active, "GET foo");
        CHECK(g.ok);
        CHECK(!g.output.empty() && g.output[0].find("bar baz") != std::string::npos);
        CHECK(!fluxlsm::execute_command(cluster, active, "BADCMD").ok);
    }
    fs::remove_all(dir);
}

int main() {
    std::cout << "Running FluxLSM unit tests...\n";
    RUN_TEST(test_crc32_and_hash);
    RUN_TEST(test_hlc_monotonic_and_receive);
    RUN_TEST(test_wal_append_and_recover);
    RUN_TEST(test_bloom_and_sstable);
    RUN_TEST(test_lsm_put_get_del_flush_compact);
    RUN_TEST(test_merkle_and_cluster_sync);
    RUN_TEST(test_script_commands);
    std::cout << "All " << g_passed << " tests passed!\n";
    return 0;
}
