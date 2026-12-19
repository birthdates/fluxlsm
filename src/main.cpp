#include "fluxlsm/cluster.hpp"
#include "fluxlsm/config.hpp"
#include "fluxlsm/script.hpp"
#include "fluxlsm/tui.hpp"

#include <iostream>
#include <string>

namespace {
void print_usage() {
    std::cout << "FluxLSM v0.1.0 — LSM-Tree KV Engine with Live Compaction, WAL & CRDT Sync Visualizer\n\n"
              << "Usage: fluxlsm [options]\n"
              << "  --demo              Preload demo cluster state (default)\n"
              << "  --data-dir <dir>    Directory for cluster WAL/SSTable persistence\n"
              << "  --theme <name>      Theme: catppuccin, dracula, nord, solarized, mono\n"
              << "  --script <file>     Execute a .flx command script and exit\n"
              << "  --export-ansi       Print rendered dashboard frame and exit\n"
              << "  --help              Show this help message\n";
}
} // namespace

int main(int argc, char** argv) {
    const std::string config_path = ".fluxlsm/config.ini";
    fluxlsm::AppConfig config = fluxlsm::AppConfig::load(config_path);

    bool demo = true;
    bool export_ansi = false;
    std::string script_path;

    for (int i = 1; i < argc; ++i) {
        std::string arg = argv[i];
        if (arg == "--help" || arg == "-h") {
            print_usage();
            return 0;
        } else if (arg == "--demo") {
            demo = true;
        } else if (arg == "--export-ansi") {
            export_ansi = true;
        } else if (arg == "--data-dir" && i + 1 < argc) {
            config.data_dir = argv[++i];
        } else if (arg == "--theme" && i + 1 < argc) {
            config.theme = fluxlsm::parse_theme(argv[++i]);
        } else if (arg == "--script" && i + 1 < argc) {
            script_path = argv[++i];
        } else {
            std::cerr << "Unknown option: " << arg << "\n";
            print_usage();
            return 1;
        }
    }

    fluxlsm::LocalCluster cluster(config.data_dir, config.memtable_flush_bytes);
    if (demo) {
        cluster.seed_demo_data();
    }

    if (!script_path.empty()) {
        size_t active = 0;
        auto res = fluxlsm::execute_script_file(cluster, active, script_path);
        for (const auto& line : res.output) {
            std::cout << line << "\n";
        }
        if (!res.ok) {
            std::cerr << "Script error: " << res.error << "\n";
            return 1;
        }
        return 0;
    }

    fluxlsm::TuiApp app(cluster, config, config_path);
    if (export_ansi) {
        std::cout << app.render_frame(104, 30);
        return 0;
    }
    return app.run();
}
