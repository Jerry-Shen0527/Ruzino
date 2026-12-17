#pragma once

#include <cstdint>
#include <map>
#include <string>
#include <vector>

#include "stage/api.h"

RUZINO_NAMESPACE_OPEN_SCOPE

// A read-only snapshot of one Stage evaluation. The editor has its own
// editable NodeTree, so only stable node IDs cross the boundary.
struct GraphCookStatus {
    struct NodeState {
        uint64_t id = 0;
        bool required = false;
        bool missing_input = false;
        std::string error;
        std::string upstream;
        std::string port;
    };
    uint64_t cook_count = 0;
    uint64_t cause = 0;
    std::string error;
    std::vector<NodeState> nodes;
    struct Output {
        std::string type;
        uint64_t revision;
        bool can_export;
    };
    std::map<std::string, Output> outputs;
};

RUZINO_NAMESPACE_CLOSE_SCOPE
