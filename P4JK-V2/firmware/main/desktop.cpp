#include "v2_diagnostics.hpp"
#include "v2_taskmgr.hpp"

namespace v2 {
esp_err_t start_page(Resources &owner)
{
    return start_diagnostics(owner, {taskmgr::home, taskmgr::open, taskmgr::shutdown, taskmgr::foreground
#ifndef P4_SIM
        , taskmgr::launch_map
#endif
    });
}
}
