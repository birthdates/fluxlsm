#pragma once

#include "fluxlsm/cluster.hpp"
#include "fluxlsm/config.hpp"

#include <string>

namespace fluxlsm {

enum class ViewTab {
    Dashboard = 0,
    Levels = 1,
    Wal = 2,
    Sync = 3,
    Console = 4,
};

class TuiApp {
public:
    TuiApp(LocalCluster& cluster, AppConfig& config, const std::string& config_path);

    // Run interactive terminal loop.
    int run();

    // Render a single frame to a string (used by --export-ansi and tests).
    std::string render_frame(int width = 104, int height = 30) const;

    void set_tab(ViewTab tab) { tab_ = tab; }

private:
    std::string render_header(int width, const ThemePalette& th) const;
    std::string render_dashboard(int width, const ThemePalette& th) const;
    std::string render_levels(int width, const ThemePalette& th) const;
    std::string render_wal(int width, const ThemePalette& th) const;
    std::string render_sync(int width, const ThemePalette& th) const;
    std::string render_console(int width, const ThemePalette& th) const;
    std::string render_help_overlay(int width, const ThemePalette& th) const;
    std::string render_footer(int width, const ThemePalette& th) const;

    void handle_key(int ch);
    void write_random_burst(size_t count);

    LocalCluster& cluster_;
    AppConfig& config_;
    std::string config_path_;
    size_t active_node_ = 0;
    ViewTab tab_ = ViewTab::Dashboard;
    bool show_help_ = false;
    bool running_ = true;
    bool input_mode_ = false;
    std::string input_buf_;
    std::string status_msg_ = "Ready. Press '?' for help, 1-5 for tabs, 's' to sync, 'c' to compact.";
    std::vector<std::string> console_log_;
    uint64_t burst_seq_ = 1;
};

} // namespace fluxlsm
