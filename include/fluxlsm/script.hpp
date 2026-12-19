#pragma once

#include "fluxlsm/cluster.hpp"

#include <string>
#include <vector>

namespace fluxlsm {

struct ScriptResult {
    bool ok = true;
    size_t commands_run = 0;
    std::vector<std::string> output;
    std::string error;
};

// Executes simple .flx command scripts or REPL commands against the cluster.
// Supported: PUT <key> <val>, GET <key>, DEL <key>, NODE <idx>, FLUSH, COMPACT,
//            SYNC, PARTITION <idx>, STATS, MERKLE, UNDO, REDO, SLEEP <ms>
ScriptResult execute_command(LocalCluster& cluster, size_t& active_node, const std::string& line);
ScriptResult execute_script_file(LocalCluster& cluster, size_t& active_node, const std::string& path);

} // namespace fluxlsm
