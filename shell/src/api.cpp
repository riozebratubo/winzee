#include "src/api.h"

namespace wz {
namespace api {

void connect()
{
    connect_host();
    connect_tasks();
    connect_jumps();
    connect_pins();
    connect_clock();
    connect_apps();
    connect_settings();
    connect_tray();
}

} // namespace api
} // namespace wz
