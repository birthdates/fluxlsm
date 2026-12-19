#include "fluxlsm/config.hpp"

#include <filesystem>
#include <fstream>
#include <sstream>

namespace fluxlsm {

ThemePalette get_theme(ThemeId id) {
    ThemePalette p;
    p.reset = "\033[0m";
    p.bold = "\033[1m";
    p.dim = "\033[2m";

    switch (id) {
        case ThemeId::Catppuccin:
            p.name = "catppuccin";
            p.fg = "\033[38;5;252m";
            p.muted = "\033[38;5;244m";
            p.accent = "\033[38;5;141m";
            p.accent2 = "\033[38;5;117m";
            p.ok = "\033[38;5;114m";
            p.warn = "\033[38;5;221m";
            p.err = "\033[38;5;210m";
            p.border = "\033[38;5;60m";
            p.header_bg = "\033[48;5;236m";
            p.bar_fill = "█";
            p.bar_empty = "░";
            break;
        case ThemeId::Dracula:
            p.name = "dracula";
            p.fg = "\033[38;5;255m";
            p.muted = "\033[38;5;103m";
            p.accent = "\033[38;5;212m";
            p.accent2 = "\033[38;5;117m";
            p.ok = "\033[38;5;84m";
            p.warn = "\033[38;5;228m";
            p.err = "\033[38;5;203m";
            p.border = "\033[38;5;61m";
            p.header_bg = "\033[48;5;235m";
            p.bar_fill = "█";
            p.bar_empty = "·";
            break;
        case ThemeId::Nord:
            p.name = "nord";
            p.fg = "\033[38;5;253m";
            p.muted = "\033[38;5;245m";
            p.accent = "\033[38;5;110m";
            p.accent2 = "\033[38;5;109m";
            p.ok = "\033[38;5;108m";
            p.warn = "\033[38;5;179m";
            p.err = "\033[38;5;131m";
            p.border = "\033[38;5;66m";
            p.header_bg = "\033[48;5;236m";
            p.bar_fill = "▓";
            p.bar_empty = "░";
            break;
        case ThemeId::Solarized:
            p.name = "solarized";
            p.fg = "\033[38;5;250m";
            p.muted = "\033[38;5;242m";
            p.accent = "\033[38;5;37m";
            p.accent2 = "\033[38;5;33m";
            p.ok = "\033[38;5;64m";
            p.warn = "\033[38;5;136m";
            p.err = "\033[38;5;160m";
            p.border = "\033[38;5;240m";
            p.header_bg = "\033[48;5;234m";
            p.bar_fill = "█";
            p.bar_empty = "░";
            break;
        case ThemeId::Mono:
            p.name = "mono";
            p.fg = "";
            p.muted = "";
            p.accent = "";
            p.accent2 = "";
            p.ok = "";
            p.warn = "";
            p.err = "";
            p.border = "";
            p.header_bg = "";
            p.reset = "";
            p.bold = "";
            p.dim = "";
            p.bar_fill = "#";
            p.bar_empty = ".";
            break;
    }
    return p;
}

ThemeId next_theme(ThemeId id) {
    int n = (static_cast<int>(id) + 1) % 5;
    return static_cast<ThemeId>(n);
}

ThemeId parse_theme(const std::string& name) {
    if (name == "dracula") return ThemeId::Dracula;
    if (name == "nord") return ThemeId::Nord;
    if (name == "solarized") return ThemeId::Solarized;
    if (name == "mono") return ThemeId::Mono;
    return ThemeId::Catppuccin;
}

AppConfig AppConfig::load(const std::string& path) {
    AppConfig cfg;
    std::ifstream in(path);
    if (!in.is_open()) return cfg;
    std::string line;
    while (std::getline(in, line)) {
        auto eq = line.find('=');
        if (eq == std::string::npos) continue;
        std::string k = line.substr(0, eq);
        std::string v = line.substr(eq + 1);
        if (k == "theme") cfg.theme = parse_theme(v);
        else if (k == "data_dir") cfg.data_dir = v;
        else if (k == "memtable_flush_bytes") cfg.memtable_flush_bytes = std::stoull(v);
        else if (k == "auto_compact") cfg.auto_compact = (v == "1" || v == "true");
    }
    return cfg;
}

bool AppConfig::save(const std::string& path) const {
    std::filesystem::path p(path);
    if (p.has_parent_path()) {
        std::filesystem::create_directories(p.parent_path());
    }
    std::ofstream out(path, std::ios::trunc);
    if (!out.is_open()) return false;
    out << "theme=" << get_theme(theme).name << "\n";
    out << "data_dir=" << data_dir << "\n";
    out << "memtable_flush_bytes=" << memtable_flush_bytes << "\n";
    out << "auto_compact=" << (auto_compact ? "true" : "false") << "\n";
    return true;
}

} // namespace fluxlsm
