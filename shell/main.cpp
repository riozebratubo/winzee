// winzee_shell: the host is ui::Shell (ui/shell.dil), whose own window -- the
// app's -- is never shown at start. It makes one bar Window per monitor.

#include "dil/app/dil_app.h"

#include "shell.dil.h"
#include "src/app.h"

int dil_main(dil::Application& app)
{
    wz::app::start();
    return app.run<ui::Shell>();
}
