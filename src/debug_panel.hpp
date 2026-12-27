#pragma once

#include <string>

// Selected by the per-DLL build configuration. The shared hook library must
// not require the panel implementation in regular builds or in IFS targets.
struct DebugPanel {
    void (*start)();
    std::string (*ea3_fault)();
    void (*report)(const std::string& diagnostic);
};

extern const DebugPanel gitadorahax_debug;
