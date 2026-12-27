#pragma once

#include <optional>

#include "utils.hpp"

void init_gitadora_customs(bool offline_probe = false);
std::optional<istring> gitadora_customs_path(const istring& path, istring_view avs_path = {});
const char* gitadora_customs_title(uintptr_t return_rva, int id);
