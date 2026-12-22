// winzee_setup: one window (ui/setup.dil) over src/installer.cpp, which finds
// out what is installed and does the installing.

#include "dil/app/dil_app.h"

#include "setup.dil.h"
#include "src/installer.h"

int dil_main(dil::Application& app)
{
    wz::setup::start();
    return app.run<ui::Setup>();
}
