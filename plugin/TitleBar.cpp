#include "TitleBar.hpp"

#include <hyprland/src/Compositor.hpp>
#include <hyprland/src/config/ConfigManager.hpp>
#include <hyprland/src/config/shared/actions/ConfigActions.hpp>
#include <hyprland/src/desktop/rule/windowRule/WindowRuleApplicator.hpp>
#include <hyprland/src/desktop/state/FocusState.hpp>
#include <hyprland/src/desktop/state/LayerState.hpp>
#include <hyprland/src/desktop/state/ViewHitTester.hpp>
#include <hyprland/src/desktop/state/WindowState.hpp>
#include <hyprland/src/desktop/view/LayerSurface.hpp>
#include <hyprland/src/desktop/view/window/Window.hpp>
#include <hyprland/src/desktop/view/window/WindowPresentation.hpp>
#include <hyprland/src/event/EventBus.hpp>
#include <hyprland/src/layout/LayoutManager.hpp>
#include <hyprland/src/managers/SeatManager.hpp>
#include <hyprland/src/managers/fullscreen/FullscreenController.hpp>
#include <hyprland/src/managers/input/InputManager.hpp>
#include <hyprland/src/pointer/cursor/CursorShapeOverrideController.hpp>
#include <hyprland/src/protocols/LayerShell.hpp>
#include <hyprland/src/render/OpenGL.hpp>
#include <hyprland/src/render/Renderer.hpp>

#include <algorithm>

#include "ContextMenu.hpp"
#include "DecorationMode.hpp"
#include "HiddenBars.hpp"
#include "Minimize.hpp"
#include "PalkkiConfig.hpp"
#include "TitleBarPass.hpp"
#include "Maximize.hpp"
#include "Util.hpp"
#include "globals.hpp"

using namespace Render::GL;

constexpr int DOUBLE_CLICK_MS = 400;
static constexpr CTitleBar::eButton BUTTONS[] = {
    CTitleBar::eButton::CLOSE, CTitleBar::eButton::MAXIMIZE, CTitleBar::eButton::MINIMIZE};
constexpr int BUTTON_HIT_SLOP = 3; // px around a button that still counts as a hit

static CHyprColor color(Config::INTEGER value) { return CHyprColor{sc<uint64_t>(value)}; }

// palkki's config file wins over the plugin:palkki option
static CHyprColor color(const std::optional<CHyprColor> &palkki, Config::INTEGER option) {
    return palkki ? *palkki : color(option);
}

// The bar whose resize band set the cursor. Hyprland shows its own resize cursors only within
// extend_border_grab_area of the window's content, and the bar pushes the top one under itself;
// the band above the bar gets them from here. It uses the lowest override group, which
// Hyprland leaves alone, so its own edge and drag cursors still win.
static CTitleBar *s_edgeCursorOwner = nullptr;

CTitleBar::CTitleBar(PHLWINDOW window) : IHyprWindowDecoration(window), m_window(window) {
    m_hidden = !shouldShow();

    m_mouseButtonListener = Event::bus()->m_events.input.mouse.button.listen(
        [this](IPointer::SButtonEvent e, Event::SCallbackInfo &info) { onMouseButton(info, e); });
    m_mouseMoveListener = Event::bus()->m_events.input.mouse.move.listen(
        [this](Vector2D, Event::SCallbackInfo &) { onMouseMove(); });
}

CTitleBar::~CTitleBar() {
    releaseEdgeCursor();
    if (m_dragging)
        g_layoutManager->endDragTarget();
    std::erase(g_state->bars, m_self);
}

// ---------- visibility ----------

bool CTitleBar::shouldShow() {
    const auto window = m_window.lock();
    if (!window || !g_state->config.enabled->value() || m_hiddenByUser)
        return false;

    // honour Hyprland's own "decorate = false" window rule
    if (!window->m_ruleApplicator->decorate().valueOrDefault())
        return false;

    if (excluded(window))
        return false;

    return wantsServerDecorations(window);
}

// Some apps ask the compositor to decorate them and then draw their own title bar anyway
// (Electron apps with a custom frame, Zed). Nothing in the protocol tells them apart; the
// bar's right-click menu adds them to HiddenBars.
bool CTitleBar::excluded(PHLWINDOW window) {
    return HiddenBars::contains(window->metadata().appID());
}

void CTitleBar::refreshVisibility() {
    const bool hidden = !shouldShow();
    if (hidden == m_hidden)
        return;

    m_hidden = hidden;
    if (hidden)
        endDrag();
    g_pDecorationPositioner->repositionDeco(this);
    if (const auto window = m_window.lock())
        window->layoutTarget()->recalc();
    damageEntire();
}

void CTitleBar::hideForWindow() {
    m_hiddenByUser = true;
    refreshVisibility();
}

void CTitleBar::onConfigReloaded() {
    m_titleTex = nullptr;
    refreshVisibility();
    g_pDecorationPositioner->repositionDeco(this);
    damageEntire();
}

// ---------- positioning ----------

SDecorationPositioningInfo CTitleBar::getPositioningInfo() {
    const int height = m_hidden ? 0 : g_state->config.height->value();

    SDecorationPositioningInfo info;
    info.policy = m_hidden ? DECORATION_POSITION_ABSOLUTE : DECORATION_POSITION_STICKY;
    info.edges = DECORATION_EDGE_TOP;
    info.priority = 10005; // above the border's, so the border wraps window and bar together
    info.reserved = true;
    info.desiredExtents = {{0.0, sc<double>(height)}, {0.0, 0.0}};
    return info;
}

void CTitleBar::onPositioningReply(const SDecorationPositioningReply &reply) {
    m_assignedBox = reply.assignedGeometry;
}

CBox CTitleBar::assignedBoxGlobal() {
    const auto window = m_window.lock();
    if (!validMapped(window))
        return {};

    CBox box = m_assignedBox;
    box.translate(g_pDecorationPositioner->getEdgeDefinedPoint(DECORATION_EDGE_TOP, window));

    return box.translate(renderOffset(window));
}

Vector2D CTitleBar::renderOffset(PHLWINDOW window) {
    const auto workspace = window->m_workspace;
    if (!workspace || (window->m_state & Desktop::View::WINDOW_STATE_PINNED))
        return {};
    return workspace->m_renderOffset->value();
}

// ---------- drawing ----------

void CTitleBar::draw(Render::CRenderContext &ctx, PHLMONITOR, const float &a,
                     const Render::SWindowRenderPresentation &) {
    // The decoration mode can change after the window opened (a client may unset it),
    // so it is checked every frame the window draws. The lookup is a short map walk.
    refreshVisibility();

    if (m_hidden || !validMapped(m_window))
        return;

    Render::IHyprRenderer::addPassElement(ctx, makeUnique<CTitleBarPassElement>(this, a));
}

void CTitleBar::renderPass(Render::CRenderContext &ctx, PHLMONITOR monitor, float a) {
    const auto window = m_window.lock();
    if (!window || !monitor)
        return;

    const auto &cfg = g_state->config;
    const bool focused = Desktop::focusState()->window() == window;
    const float scale = monitor->m_scale;

    const auto &palkki = PalkkiConfig::colors();
    CHyprColor barColor = focused ? color(palkki.bar, cfg.barColor->value())
                                  : color(palkki.barInactive, cfg.barColorInactive->value());
    barColor.a *= a;

    const auto decoBox = assignedBoxGlobal();
    const auto rounding = window->presentation().rounding(); // the border sits outside the bar
    const int scaledRounding = rounding > 0 ? std::max(0, sc<int>(rounding * scale) - 2) : 0;

    // The bar is drawn taller than it is and rounded at all four corners; the window's own
    // area is masked out with the stencil, which leaves only the rounded top showing.
    CBox barBox = {decoBox.x - monitor->m_position.x, decoBox.y - monitor->m_position.y, decoBox.w,
                   decoBox.h + rounding * 3.0};
    barBox.translate(window->presentation().floatingOffset()).scale(scale).round();
    if (barBox.w < 1 || barBox.h < 1)
        return;

    g_pHyprOpenGL->scissor(ctx, barBox);

    if (rounding > 0) {
        const auto pos = window->position(Desktop::View::IGeometric::GEOMETRIC_CURRENT);
        const auto size = window->size(Desktop::View::IGeometric::GEOMETRIC_CURRENT);
        // +1/-2 keeps a hairline of bar under the window edge instead of a gap
        CBox windowBox = {
            pos.x + window->presentation().floatingOffset().x - monitor->m_position.x + 1,
            pos.y + window->presentation().floatingOffset().y - monitor->m_position.y + 1,
            size.x - 2, size.y - 2};
        if (windowBox.w < 1 || windowBox.h < 1) {
            g_pHyprOpenGL->scissor(ctx, nullptr);
            return;
        }
        windowBox.translate(renderOffset(window)).scale(scale).round();

        glStencilMask(0xFF);
        glClearStencil(0);
        glClear(GL_STENCIL_BUFFER_BIT);
        g_pHyprOpenGL->setCapStatus(GL_STENCIL_TEST, true);
        glStencilFunc(GL_ALWAYS, 1, -1);
        glStencilOp(GL_KEEP, GL_KEEP, GL_REPLACE);
        glColorMask(GL_FALSE, GL_FALSE, GL_FALSE, GL_FALSE);
        g_pHyprOpenGL->renderRect(
            ctx, windowBox, CHyprColor(0, 0, 0, 0),
            {.round = scaledRounding, .roundingPower = window->presentation().roundingPower()});
        glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
        glStencilFunc(GL_NOTEQUAL, 1, -1);
        glStencilOp(GL_KEEP, GL_KEEP, GL_REPLACE);
    }

    g_pHyprOpenGL->renderRect(
        ctx, barBox, barColor,
        {.round = scaledRounding, .roundingPower = window->presentation().roundingPower()});

    if (rounding > 0) {
        glClearStencil(0);
        glClear(GL_STENCIL_BUFFER_BIT);
        g_pHyprOpenGL->setCapStatus(GL_STENCIL_TEST, false);
        glStencilMask(-1);
        glStencilFunc(GL_ALWAYS, 1, 0xFF);
    }

    g_pHyprOpenGL->scissor(ctx, nullptr);

    // buttons, right to left: close, maximize, minimize
    for (const auto button : BUTTONS) {
        // unfocused windows get grey buttons, which take their colour back under the cursor
        const bool coloured = focused || m_hovered == button;
        const auto own =
            button == eButton::CLOSE      ? color(palkki.close, cfg.closeColor->value())
            : button == eButton::MAXIMIZE ? color(palkki.maximize, cfg.maximizeColor->value())
                                          : color(palkki.minimize, cfg.minimizeColor->value());
        CHyprColor buttonColor =
            coloured ? own : color(palkki.textInactive, cfg.textColorInactive->value());
        if (m_hovered != button)
            buttonColor.a *= 0.8F;
        buttonColor.a *= a;

        CBox box = buttonBox(button, decoBox.w);
        box.translate({barBox.x / scale, barBox.y / scale}).scale(scale).round();
        g_pHyprOpenGL->renderRect(ctx, box, buttonColor,
                                  {.round = sc<int>(box.w / 2.0), .roundingPower = 2.F});
    }

    // title, left aligned, clipped before the buttons
    const auto padding = cfg.padding->value();
    const int textSize = std::round(cfg.textSize->value() * scale);
    const int maxWidth =
        std::max(0, sc<int>((buttonBox(eButton::MINIMIZE, decoBox.w).x - padding * 2) * scale));
    const auto title = window->metadata().title();
    const auto textCol = focused ? color(palkki.text, cfg.textColor->value())
                                 : color(palkki.textInactive, cfg.textColorInactive->value());

    if (title.empty() || maxWidth < 1)
        return;

    if (!m_titleTex || m_titleTex->m_texID == 0 || m_titleTexText != title ||
        m_titleTexColor != textCol || m_titleTexSize != textSize || m_titleTexWidth != maxWidth) {
        m_titleTex = g_pHyprRenderer->renderText(title, textCol, textSize, false, cfg.font->value(),
                                                 maxWidth);
        m_titleTexText = title;
        m_titleTexColor = textCol;
        m_titleTexSize = textSize;
        m_titleTexWidth = maxWidth;
    }

    if (!m_titleTex)
        return;

    const double barHeight = decoBox.h * scale;
    CBox textBox = {barBox.x + padding * scale, barBox.y + (barHeight - m_titleTex->m_size.y) / 2.0,
                    m_titleTex->m_size.x, m_titleTex->m_size.y};
    textBox.round();
    g_pHyprOpenGL->renderTexture(ctx, m_titleTex, textBox, {.a = a});
}

// ---------- buttons ----------

CBox CTitleBar::buttonBox(eButton button, double barWidth) {
    const double size = g_state->config.buttonSize->value();
    const double padding = g_state->config.padding->value();
    const double height = g_state->config.height->value();
    const double y = std::floor((height - size) / 2.0);
    const double closeX = barWidth - padding - size;

    // close at the right end, then maximize, then minimize
    const int slot = button == eButton::CLOSE ? 0 : button == eButton::MAXIMIZE ? 1 : 2;
    return {closeX - slot * (padding + size), y, size, size};
}

CTitleBar::eButton CTitleBar::buttonAt(const Vector2D &coords, double barWidth) {
    for (const auto button : BUTTONS) {
        if (buttonBox(button, barWidth).expand(BUTTON_HIT_SLOP).containsPoint(coords))
            return button;
    }
    return eButton::NONE;
}

void CTitleBar::toggleMaximize() {
    const auto window = m_window.lock();
    if (!window)
        return;

    Maximize::toggle(window);
}

// For apps that draw their own title bar but still ask for one from the compositor: the bar
// can be hidden for this window, or for every window of the app from now on.
void CTitleBar::openMenu() {
    const auto window = m_window.lock();
    if (!window)
        return;

    m_hovered = eButton::NONE;
    damageEntire();

    std::vector<ContextMenu::SItem> items;
    items.push_back({"Hide title bar", [bar = m_self] {
                         if (const auto b = bar.lock())
                             b->hideForWindow();
                     }});

    const auto appID = window->metadata().appID();
    if (!appID.empty()) {
        items.push_back({"Always hide for " + appID, [appID] {
                             HiddenBars::add(appID);
                             forEach([](CTitleBar &bar) { bar.refreshVisibility(); });
                         }});
    }

    ContextMenu::open(window, std::move(items));
}

// ---------- input ----------

void CTitleBar::focusAndRaise(PHLWINDOW window) {
    if (Desktop::focusState()->window() != window)
        Desktop::focusState()->fullWindowFocus(window, Desktop::FOCUS_REASON_CLICK);
    if (window->isFloating())
        Desktop::windowState()->raise(window);
}

bool CTitleBar::inBar(const Vector2D &coords, const CBox &bar) {
    return coords.x >= 0 && coords.y >= 0 && coords.x < bar.w && coords.y < bar.h;
}

Vector2D CTitleBar::cursorRelativeToBar() {
    return g_pInputManager->getMouseCoordsInternal() - assignedBoxGlobal().pos();
}

bool CTitleBar::inputIsValid() {
    const auto window = m_window.lock();
    if (m_hidden || !validMapped(window))
        return false;

    if (g_pSeatManager->m_seatGrab &&
        !g_pSeatManager->m_seatGrab->accepts(window->wlSurface()->resource()))
        return false;

    const auto mouse = g_pInputManager->getMouseCoordsInternal();
    const auto monitor = Desktop::focusState()->monitor();
    if (!monitor)
        return false;

    Desktop::CViewHitTester hitTester{*Desktop::viewState()};

    // another window on top of this bar owns the click
    const auto windowAtCursor =
        hitTester.windowAt(mouse, Desktop::View::RESERVED_EXTENTS | Desktop::View::INPUT_EXTENTS |
                                      Desktop::View::ALLOW_FLOATING);
    if (windowAtCursor != window && (window != Desktop::focusState()->window() || windowAtCursor))
        return false;

    // so do layer surfaces above windows (palkki itself, notifications, launchers)
    PHLLS layer = nullptr;
    Vector2D surfaceCoords;
    for (const auto level : {ZWLR_LAYER_SHELL_V1_LAYER_TOP, ZWLR_LAYER_SHELL_V1_LAYER_OVERLAY}) {
        hitTester.layerSurfaceAt(mouse, &monitor->m_layerSurfaceLayers[level], &surfaceCoords,
                                 &layer);
        if (layer)
            return false;
    }

    return true;
}

void CTitleBar::onMouseButton(Event::SCallbackInfo &info, const IPointer::SButtonEvent &e) {
    if (e.state != WL_POINTER_BUTTON_STATE_PRESSED) {
        // The release of a press this bar took belongs to the bar too; letting it through
        // would hand the app a release without a press.
        if (m_cancelledDown)
            info.cancelled = true;
        m_cancelledDown = false;
        m_dragPending = false;
        endDrag();
        return;
    }

    // taken already, by the right-click menu over this bar
    if (info.cancelled)
        return;

    if (!inputIsValid())
        return;

    const auto window = m_window.lock();
    const auto box = assignedBoxGlobal();
    const auto coords = cursorRelativeToBar();

    if (e.button == BTN_LEFT && startTopEdgeResize(info, window, coords, box.w))
        return;

    if (!inBar(coords, box))
        return;

    // a context menu that overlaps the bar gets its own clicks
    if (window->hasPopupAt(coords + box.pos()))
        return;

    focusAndRaise(window);

    info.cancelled = true;
    m_cancelledDown = true;

    if (e.button == BTN_RIGHT) {
        openMenu();
        return;
    }
    if (e.button != BTN_LEFT)
        return;

    switch (buttonAt(coords, box.w)) {
    case eButton::CLOSE:
        (void)Config::Actions::closeWindow(window);
        return;
    case eButton::MAXIMIZE:
        toggleMaximize();
        return;
    case eButton::MINIMIZE:
        Minimize::minimize(window);
        return;
    case eButton::NONE:
        break;
    }

    const auto sinceLast =
        std::chrono::duration_cast<std::chrono::milliseconds>(Time::steadyNow() - m_lastDown)
            .count();
    if (sinceLast < DOUBLE_CLICK_MS) {
        m_dragPending = false;
        m_lastDown = {};
        toggleMaximize();
        return;
    }

    m_lastDown = Time::steadyNow();
    m_dragPending = true; // the drag starts on the first motion, so a plain click doesn't move
}

// Hyprland measures its resize-on-border band from the window's content, which puts the top
// band under the bar, where a press moves the window instead. So the band above the bar, over
// the border and the grab area beyond it, starts the resize here.
uint8_t CTitleBar::topEdgeAt(PHLWINDOW window, const Vector2D &coords, const Vector2D &barSize) {
    static const auto RESIZEONBORDER = CConfigValue<Config::INTEGER>("general:resize_on_border");
    static const auto EXTENDGRAB = CConfigValue<Config::INTEGER>("general:extend_border_grab_area");

    if (!*RESIZEONBORDER || !window->isFloating() || Fullscreen::controller()->isFullscreen(window) ||
        Maximize::isMaximized(window))
        return Layout::CORNER_NONE;

    const double grab = window->presentation().borderSize() + *EXTENDGRAB;
    if (coords.y < -grab || coords.x < -grab || coords.x >= barSize.x + grab)
        return Layout::CORNER_NONE;

    // Beside the bar: Hyprland's side bands reach only grab px above the content, short of the
    // top of a taller bar. The whole height of the bar counts as the top corner, as the part
    // of it Hyprland covers does.
    if (coords.y >= 0) {
        if (coords.y >= barSize.y)
            return Layout::CORNER_NONE;
        if (coords.x < 0)
            return Layout::CORNER_TOPLEFT;
        if (coords.x >= barSize.x)
            return Layout::CORNER_TOPRIGHT;
        return Layout::CORNER_NONE; // on the bar itself
    }

    // above the bar; corners as wide as Hyprland's own: rounding, border and 10 px
    const double corner = Util::resizeCornerSize(window);
    if (coords.x < corner)
        return Layout::CORNER_TOPLEFT;
    if (coords.x >= barSize.x - corner)
        return Layout::CORNER_TOPRIGHT;
    return Layout::CORNER_TOP;
}

bool CTitleBar::startTopEdgeResize(Event::SCallbackInfo &info, PHLWINDOW window,
                                   const Vector2D &coords, double barWidth) {
    const auto edge = sc<Layout::eRectCorner>(topEdgeAt(window, coords, {barWidth, assignedBoxGlobal().h}));
    if (edge == Layout::CORNER_NONE)
        return false;

    focusAndRaise(window); // a resize only happens to floating windows

    // the edge under the cursor, as Hyprland does for its own bands; without it Hyprland
    // picks the nearest corner and the top edge would resize diagonally
    g_layoutManager->beginDragTarget(window->layoutTarget(), MBIND_RESIZE, edge);

    // Hyprland never sees the press, so it won't see the release either: the release
    // handler ends this resize the same way it ends a move.
    info.cancelled = true;
    m_cancelledDown = true;
    m_dragging = true;
    m_dragPending = false;
    return true;
}

void CTitleBar::updateEdgeCursor() {
    static const auto HOVERICON = CConfigValue<Config::INTEGER>("general:hover_icon_on_border");

    uint8_t edge = Layout::CORNER_NONE;
    if (*HOVERICON && !m_hidden && validMapped(m_window) && !g_layoutManager->dragController()->target() &&
        inputIsValid())
        edge = topEdgeAt(m_window.lock(), cursorRelativeToBar(), assignedBoxGlobal().size());

    if (edge == Layout::CORNER_NONE) {
        releaseEdgeCursor();
        return;
    }

    const char *shape = edge == Layout::CORNER_TOPLEFT    ? "top_left_corner"
                        : edge == Layout::CORNER_TOPRIGHT ? "top_right_corner"
                                                          : "top_side";
    Pointer::Cursor::overrideController->setOverride(shape, Pointer::Cursor::CURSOR_OVERRIDE_UNKNOWN);
    s_edgeCursorOwner = this;
}

void CTitleBar::releaseEdgeCursor() {
    if (s_edgeCursorOwner != this)
        return;
    Pointer::Cursor::overrideController->unsetOverride(Pointer::Cursor::CURSOR_OVERRIDE_UNKNOWN);
    s_edgeCursorOwner = nullptr;
}

void CTitleBar::onMouseMove() {
    updateEdgeCursor();

    if (!m_hidden && validMapped(m_window)) {
        const auto box = assignedBoxGlobal();
        const auto coords = cursorRelativeToBar();
        const auto hovered = inBar(coords, box) ? buttonAt(coords, box.w) : eButton::NONE;
        if (hovered != m_hovered) {
            m_hovered = hovered;
            damageEntire();
        }
    }

    if (!m_dragPending || !validMapped(m_window))
        return;

    m_dragPending = false;
    startMove();
}

void CTitleBar::startMove() {
    const auto window = m_window.lock();
    if (!validMapped(window))
        return;

    // a maximized window comes out of maximize under the cursor: Maximize's drag hook
    g_layoutManager->beginDragTarget(window->layoutTarget(), MBIND_MOVE);
    m_dragging = true;
}

void CTitleBar::endDrag() {
    if (!m_dragging)
        return;
    g_layoutManager->endDragTarget();
    m_dragging = false;
}

// ---------- the rest of the decoration interface ----------

eDecorationType CTitleBar::getDecorationType() { return DECORATION_CUSTOM; }

void CTitleBar::updateWindow(PHLWINDOW) {
    refreshVisibility();
    damageEntire();
}

void CTitleBar::damageEntire() { g_pHyprRenderer->damageBox(assignedBoxGlobal()); }

eDecorationLayer CTitleBar::getDecorationLayer() { return DECORATION_LAYER_UNDER; }

uint64_t CTitleBar::getDecorationFlags() {
    // part of the main window: shadows and the border go around window and bar together
    return DECORATION_ALLOWS_MOUSE_INPUT | DECORATION_PART_OF_MAIN_WINDOW;
}

std::string CTitleBar::getDisplayName() { return "palkki-titlebar"; }

void CTitleBar::forEach(const std::function<void(CTitleBar &)> &fn) {
    for (const auto &bar : g_state->bars) {
        if (bar)
            fn(*bar);
    }
}

PHLWINDOW CTitleBar::owner() const { return m_window.lock(); }
