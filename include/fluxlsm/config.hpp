#pragma once

#include <cstdint>
#include <string>

namespace fluxlsm {

enum class ThemeId {
    Catppuccin = 0,
    Dracula,
    Nord,
    Solarized,
    Mono,
};

struct ThemePalette {
    std::string name;
    std::string reset;
    std::string bold;
    std::string dim;
    std::string fg;
    std::string muted;
    std::string accent;
    std::string accent2;
    std::string ok;
    std::string warn;
    std::string err;
    std::string border;
    std::string header_bg;
    std::string bar_fill;
    std::string bar_empty;
};

ThemePalette get_theme(ThemeId id);
ThemeId next_theme(ThemeId id);
ThemeId parse_theme(const std::string& name);

struct AppConfig {
    ThemeId theme = ThemeId::Catppuccin;
    std::string data_dir = "data/cluster";
    size_t memtable_flush_bytes = 2048;
    bool auto_compact = true;

    static AppConfig load(const std::string& path);
    bool save(const std::string& path) const;
};

} // namespace fluxlsm
