#include "gitadora_customs.hpp"
#include "3rd_party/MinHook.h"
#include "log.hpp"

#include <cstdio>
#include <cstdlib>
#include <string_view>

int main(int argc, char** argv) {
    log_to_stdout();
    if (argc == 4 && std::string_view(argv[1]) == "--title") {
        init_gitadora_customs(true);
        const auto rva = std::strtoull(argv[2], nullptr, 16);
        const auto id = std::atoi(argv[3]);
        const auto* title = gitadora_customs_title(rva, id);
        puts(title ? title : "<original>");
        return 0;
    }
    int first_path = 1;
    const bool verify_artwork = argc > 2 && std::string_view(argv[1]) == "--verify-artwork";
    if (verify_artwork) {
        if (!LoadLibraryExA(argv[2], nullptr, DONT_RESOLVE_DLL_REFERENCES) ||
            MH_Initialize() != MH_OK) {
            fputs("Could not map the game binary for offline hook verification\n", stderr);
            return 1;
        }
        first_path = 3;
    }
    init_gitadora_customs(!verify_artwork);
    for (int i = first_path; i < argc; ++i) {
        const auto result = gitadora_customs_path(istring(argv[i]));
        printf("%s = %s\n", argv[i], result ? result->c_str() : "<original>");
    }
    if (verify_artwork)
        MH_Uninitialize();
}
