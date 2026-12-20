#include "EdgeBarrier.hpp"

#include <hyprland/src/devices/IPointer.hpp>
#include <hyprland/src/layout/LayoutManager.hpp>
#include <hyprland/src/layout/supplementary/DragController.hpp>
#include <hyprland/src/managers/input/InputManager.hpp>
#include <hyprland/src/pointer/PointerManager.hpp>
#include <hyprland/src/state/MonitorState.hpp>

#include <algorithm>
#include <cmath>

#include "Util.hpp"
#include "globals.hpp"

// Speed is smoothed over the last few events: a single event's delta is too noisy (a mouse
// at 1000 Hz reports 0-3 px per event), and a flick toward the border should count as fast
// even if its last event before the border is a short one.
constexpr double SPEED_SMOOTHING = 0.4;  // weight of the newest event
constexpr uint32_t SPEED_RESET_MS = 100; // a pause this long starts the measurement over

using onMouseMovedFn = void (*)(CInputManager *, IPointer::SMotionEvent);

static CFunctionHook *s_hook = nullptr;
static double s_speed = 0;        // px/s
static uint32_t s_lastTimeMs = 0; // of the previous motion event

static void updateSpeed(const IPointer::SMotionEvent &e) {
    const uint32_t dt = e.timeMs - s_lastTimeMs;
    s_lastTimeMs = e.timeMs;

    if (dt > SPEED_RESET_MS) {
        s_speed = 0;
        return;
    }

    const double instant = std::hypot(e.delta.x, e.delta.y) * 1000.0 / std::max<uint32_t>(dt, 1);
    s_speed = SPEED_SMOOTHING * instant + (1 - SPEED_SMOOTHING) * s_speed;
}

// The motion with the part that would cross onto another monitor cut off, or the motion as is.
// Only while a window is being moved: a bare cursor crosses freely.
static Vector2D barrierDelta(const Vector2D &delta) {
    const auto threshold = g_state->config.edgeBarrierSpeed->value();
    if (threshold <= 0 || s_speed >= threshold || g_pInputManager->isConstrained())
        return delta;

    const auto &drag = g_layoutManager->dragController();
    if (drag->mode() != MBIND_MOVE || !drag->target())
        return delta;

    const auto from = Pointer::mgr()->position();
    const auto here = Util::monitorAt(from);
    const auto to = from + delta;
    const auto there = Util::monitorAt(to);

    // only between monitors: an outer edge already stops the cursor
    if (!here || !there || here == there)
        return delta;

    // stop on the last pixel of this monitor, on whichever axes the motion left it
    const auto &pos = here->m_position;
    const auto &size = here->m_size;
    const Vector2D stopped = {std::clamp(to.x, pos.x, pos.x + size.x - 1),
                              std::clamp(to.y, pos.y, pos.y + size.y - 1)};
    return stopped - from;
}

static void hkOnMouseMoved(CInputManager *self, IPointer::SMotionEvent e) {
    updateSpeed(e);

    // Hyprland moves the cursor by delta or, with force_no_accel, by unaccel; both are cut
    // down by the same per-axis ratio.
    const auto cut = barrierDelta(e.delta);
    if (cut != e.delta) {
        const Vector2D ratio = {e.delta.x != 0 ? cut.x / e.delta.x : 1,
                                e.delta.y != 0 ? cut.y / e.delta.y : 1};
        e.delta = cut;
        e.unaccel = {e.unaccel.x * ratio.x, e.unaccel.y * ratio.y};
    }

    reinterpret_cast<onMouseMovedFn>(s_hook->m_original)(self, std::move(e));
}

bool EdgeBarrier::init() {
    s_hook = Util::hookByName("onMouseMoved", "CInputManager::onMouseMoved",
                              reinterpret_cast<void *>(&hkOnMouseMoved));
    return s_hook;
}
