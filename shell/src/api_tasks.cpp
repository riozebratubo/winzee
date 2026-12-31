// Tasks's controller: what ui/api_tasks.dil's functions do (`global Tasks
// controller`; the interface, ui::TasksController, is dilc's). Made from the
// native bodies the .dil had.
#include "src/api.h"

#include "api_tasks.dil.h"

#include "src/tasks.h"
#include "src/thumbs.h"
#include "src/jumps.h"

#include "dil/runtime/dil_log.h"

#include <windows.h>   // GetAsyncKeyState (shiftHeld)

namespace wz {
namespace api {

namespace {

class TasksApi final : public ui::TasksController
{
public:
    void activate(const std::string& key) override { wz::tasks::activate(key); }
    void activateButton(const std::string& key) override { wz::tasks::activate_button(key); }
    void launchNew(const std::string& key, const std::string& screen) override { wz::tasks::launch_new(key, screen); }
    bool shiftHeld() const override { return (::GetAsyncKeyState(VK_SHIFT) & 0x8000) != 0; }
    void bringForward(const std::string& key) override
    {
        dil::log_info("winzee", "tasks: a drag rested on the button of window %s", key.c_str());
        wz::tasks::bring_forward(key);
    }
    void close(const std::string& key) override { wz::tasks::close(key); }
    void minimize(const std::string& key) override { wz::tasks::minimize(key); }
    bool isMinimized(const std::string& key) const override { return wz::tasks::is_minimized(key); }
    std::string frontKey(const std::string& key) const override { return wz::tasks::front_key(key); }
    bool isPrimaryScreen(const std::string& screen) const override { return wz::tasks::is_primary(screen); }
    bool pointerOnOwnPopup() const override { return wz::tasks::pointer_on_own_popup(); }
    void move(const std::string& from, const std::string& to) override { wz::tasks::move(from, to); }
    void stackOnto(const std::string& from, const std::string& onto) override { wz::tasks::stack_onto(from, onto); }
    void stackMove(const std::string& key, int to) override { wz::tasks::stack_move(key, to); }
    void stackDrop(const std::string& key, const std::string& screen) override { wz::tasks::stack_drop(key, screen); }
    void breakStack(const std::string& key) override { wz::tasks::break_stack(key); }
    void stackPop(const std::string& key, bool first) override { wz::tasks::stack_pop(key, first); }
    void stackOpenAll(const std::string& key) override { wz::tasks::stack_open_all(key); }
    void stackHideAll(const std::string& key) override { wz::tasks::stack_hide_all(key); }
    void stackCloseAll(const std::string& key) override { wz::tasks::stack_close_all(key); }
    void placed(const std::string& key, const std::string& screen, double x, double y, double w, double h, double ratio) override { wz::tasks::placed(key, screen, x, y, w, h, ratio); }
    void ghostsGone(const std::string& screen) override { wz::tasks::ghosts_gone(screen); }
    void arrivalsDone(const std::string& screen) override { wz::tasks::arrivals_done(screen); }
    void barFits(const std::string& screen, int fits) override { wz::tasks::bar_fits(screen, fits); }
    void hover(const std::string& key, const std::string& screen) override { wz::thumbs::hover(key, screen); wz::jumps::prefetch_window(key); }
    void unhover(const std::string& key) override { wz::thumbs::unhover(key); }
    void hideThumbnail() override { wz::thumbs::hide(); }
    std::string endTaskTarget(const std::string& key) override { return wz::tasks::end_task_target(key); }
    void endTask(const std::string& target) override { wz::tasks::end_task(target); }
};

TasksApi g_api;

} // namespace

void connect_tasks() { ui::Tasks::set_controller(&g_api); }

} // namespace api
} // namespace wz
