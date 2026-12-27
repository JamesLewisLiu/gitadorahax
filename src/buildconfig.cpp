#include "buildconfig.hpp"
#ifdef GITADORA_DEBUG
#include "debug_panel.hpp"
#endif

const BuildConfig g_build_config{
#ifdef CFG_VERBOSE
    .verbose_logs = true,
#endif
#ifdef CFG_LOGFILE
    .external_logfile = true,
#endif
#ifdef CFG_DEVMODE
    .developer_mode = true,
#endif
#ifdef UNPAK
    .pkfs_unpack = true,
#endif
#ifdef GITADORA_CUSTOMS
    .gitadora_customs = true,
#endif
#ifdef GITADORA_DEBUG
    .debug_panel = &gitadorahax_debug,
#endif
#ifdef SPECIAL_VER
    .special_ver = SPECIAL_VER,
#endif
};
