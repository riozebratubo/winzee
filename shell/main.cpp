// winzee_shell: the host is ui::Shell (ui/shell.dil), whose own window -- the
// app's -- is never shown at start. It makes one bar Window per monitor.

#include "dil/app/dil_app.h"

#include "shell.dil.h"
#include "src/app.h"
#include "src/work.h"

int dil_main(dil::Application& app)
{
    wz::app::start();
    const int rc = app.run<ui::Shell>();
    // The work still running off the frame thread (a launch, a shortcut being
    // read) given a moment to end before the process's own teardown: it ran
    // on into it before (src/work.h).
    wz::work::finish();
    return rc;
}
