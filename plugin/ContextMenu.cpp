#include "ContextMenu.hpp"

#include <hyprland/src/config/shared/complex/ComplexDataTypes.hpp>
#include <hyprland/src/desktop/view/window/Window.hpp>
#include <hyprland/src/event/EventBus.hpp>
#include <hyprland/src/managers/input/InputManager.hpp>
#include <hyprland/src/render/OpenGL.hpp>
#include <hyprland/src/render/Renderer.hpp>
#include <hyprland/src/render/pass/PassElement.hpp>
#include <hyprland/src/state/MonitorState.hpp>

#include <linux/input-event-codes.h>
#include <pango/pangocairo.h>

#include <algorithm>

#include "PalkkiConfig.hpp"
#include "Util.hpp"
#include "globals.hpp"

using namespace Render::GL;

// palkki's own menu metrics (src/main.c)
constexpr int PAD_Y = 4;
constexpr int PAD_X = 12;
constexpr int ROW_H = 26;
constexpr int MIN_W = 140;
constexpr int MAX_W = 420;

static struct {
    bool open = false;
    PHLWINDOWREF window;
    CBox box; // global, logical
    std::vector<ContextMenu::SItem> items;
    int hover = -1;
    bool pressed = false; // a press on the menu waits for its release

    // row labels, rendered for one scale and colour
    std::vector<SP<Render::ITexture>> textures;
    float texScale = 0;
    CHyprColor texColor;
} s;

static CHyprSignalListener s_buttonListener, s_moveListener, s_keyListener, s_closeListener,
    s_stageListener;

// palkki's menu colours (background, button_active, text, button), from its config file;
// the title bar's own colours otherwise
static CHyprColor menuColor(const std::optional<CHyprColor> &palkki, CHyprColor fallback) {
    auto c = palkki ? *palkki : fallback;
    c.a = 1.0;
    return c;
}
// translucent like palkki's menus (`menu_opacity`), unless `menu_transparency = off`
static CHyprColor background() {
    auto c = PalkkiConfig::colors().menuBackground.value_or(
        CHyprColor{sc<uint64_t>(g_state->config.barColor->value())});
    if (PalkkiConfig::menu().opacity >= 0)
        c.a = PalkkiConfig::menu().opacity / 100.0;
    if (!PalkkiConfig::menu().transparency)
        c.a = 1.0;
    return c;
}
static bool blurred() {
    return background().a < 1.0 && PalkkiConfig::menu().blur;
}
static CHyprColor hoverColor() {
    return menuColor(PalkkiConfig::colors().menuHover, CHyprColor{0xff45475aULL});
}
static CHyprColor outlineColor() {
    return menuColor(PalkkiConfig::colors().menuOutline, CHyprColor{0xff313244ULL});
}
static CHyprColor textColor() {
    return menuColor(PalkkiConfig::colors().menuText,
                     CHyprColor{sc<uint64_t>(g_state->config.textColor->value())});
}

static int textWidth(const std::string &text) {
    PangoContext *context = pango_font_map_create_context(pango_cairo_font_map_get_default());
    PangoLayout *layout = pango_layout_new(context);
    g_object_unref(context);
    PangoFontDescription *font = pango_font_description_new();
    pango_font_description_set_family(font, g_state->config.font->value().c_str());
    pango_font_description_set_absolute_size(font, g_state->config.textSize->value() * PANGO_SCALE);
    pango_layout_set_font_description(layout, font);
    pango_layout_set_text(layout, text.c_str(), -1);
    PangoRectangle ink = {}, logical = {};
    pango_layout_get_pixel_extents(layout, &ink, &logical);
    pango_font_description_free(font);
    g_object_unref(layout);
    return std::max(logical.width, ink.x + ink.width);
}

static void damage() { g_pHyprRenderer->damageBox(s.box.copy().expand(2)); }

static int rowAt(const Vector2D &point) {
    if (!s.box.containsPoint(point))
        return -1;
    const int row = std::floor((point.y - s.box.y - PAD_Y) / ROW_H);
    return row >= 0 && row < sc<int>(s.items.size()) ? row : -1;
}

// ---------- drawing ----------

static void render(Render::CRenderContext &ctx, PHLMONITOR monitor) {
    const float scale = monitor->m_scale;
    const auto text = textColor();

    if (s.textures.size() != s.items.size() || s.texScale != scale || s.texColor != text) {
        s.textures.clear();
        const int size = std::round(g_state->config.textSize->value() * scale);
        const int maxWidth = std::round((s.box.w - PAD_X * 2) * scale);
        for (const auto &item : s.items)
            s.textures.emplace_back(g_pHyprRenderer->renderText(
                item.label, text, size, false, g_state->config.font->value(), maxWidth));
        s.texScale = scale;
        s.texColor = text;
    }

    const auto local = [&](CBox box) {
        return box.translate(-monitor->m_position).scale(scale).round();
    };

    // corners rounded like palkki's menus (`corner_radius`), no rounder than the menu allows
    const int round = std::round(
        std::min<double>(PalkkiConfig::menu().cornerRadius, std::min(s.box.w, s.box.h) / 2) *
        scale);
    const auto menuBox = local(s.box);
    g_pHyprOpenGL->renderRect(ctx, menuBox, background(), {.round = round, .blur = blurred()});
    const int line = std::max(1, sc<int>(std::round(scale)));
    g_pHyprOpenGL->renderBorder(ctx, menuBox.copy().expand(-line),
                                Config::CGradientValueData{outlineColor()},
                                {.round = std::max(0, round - line), .borderSize = line});

    for (size_t i = 0; i < s.items.size(); i++) {
        const CBox row = {s.box.x + 1, s.box.y + PAD_Y + i * ROW_H, s.box.w - 2, ROW_H};
        if (sc<int>(i) == s.hover) {
            // the whole menu's rounded shape, cut to the row: a row by a corner follows it
            CRegion clip = ctx.m_data.damage.copy().intersect(local(row));
            g_pHyprOpenGL->renderRect(ctx, menuBox.copy().expand(-line), hoverColor(),
                                      {.damage = &clip, .round = std::max(0, round - line)});
        }

        const auto &tex = s.textures[i];
        if (!tex)
            continue;
        const auto rowBox = local(row);
        CBox textBox = {sc<double>(std::round((s.box.x + PAD_X - monitor->m_position.x) * scale)),
                        rowBox.y + (rowBox.h - tex->m_size.y) / 2.0, tex->m_size.x,
                        tex->m_size.y};
        g_pHyprOpenGL->renderTexture(ctx, tex, textBox.round(), {.a = 1.F});
    }
}

class CMenuPassElement : public IPassElement {
  public:
    virtual std::vector<UP<IPassElement>> draw(Render::CRenderContext &ctx) override {
        if (s.open && ctx.m_data.pMonitor)
            render(ctx, ctx.m_data.pMonitor.lock());
        return {};
    }
    virtual bool needsLiveBlur(Render::CRenderContext &) override { return blurred(); }
    virtual bool needsPrecomputeBlur(Render::CRenderContext &) override { return false; }
    virtual std::optional<CBox> boundingBox(Render::CRenderContext &ctx) override {
        return s.box.copy().translate(-ctx.m_data.pMonitor->m_position).expand(2);
    }
    virtual const char *passName() override { return "CPalkkiMenuPassElement"; }
    virtual ePassElementType type() override { return EK_CUSTOM; }
};

// ---------- input ----------

static void onButton(const IPointer::SButtonEvent &e, Event::SCallbackInfo &info) {
    if (!s.open)
        return;

    const auto mouse = g_pInputManager->getMouseCoordsInternal();

    if (e.state == WL_POINTER_BUTTON_STATE_PRESSED) {
        // taken already: the press on a title bar that opened this menu
        if (info.cancelled)
            return;
        if (!s.box.containsPoint(mouse)) {
            ContextMenu::close(); // and the click goes on to whatever is there
            return;
        }
        info.cancelled = true;
        s.pressed = true;
        return;
    }

    if (!s.pressed)
        return;
    info.cancelled = true; // its press never reached anything else
    s.pressed = false;

    const int row = rowAt(mouse);
    if (row < 0)
        return;
    auto action = s.items[row].action;
    ContextMenu::close();
    if (action)
        action();
}

static void onMove() {
    if (!s.open)
        return;
    const int hover = rowAt(g_pInputManager->getMouseCoordsInternal());
    if (hover != s.hover) {
        s.hover = hover;
        damage();
    }
}

// ---------- the interface ----------

void ContextMenu::init() {
    s_buttonListener = Event::bus()->m_events.input.mouse.button.listen(
        [](IPointer::SButtonEvent e, Event::SCallbackInfo &info) { onButton(e, info); });
    s_moveListener = Event::bus()->m_events.input.mouse.move.listen(
        [](Vector2D, Event::SCallbackInfo &) { onMove(); });
    s_keyListener = Event::bus()->m_events.input.keyboard.key.listen(
        [](IKeyboard::SKeyEvent e, Event::SCallbackInfo &info) {
            if (s.open && e.keycode == KEY_ESC) {
                info.cancelled = true; // the release too, or the app would get only that
                if (e.state == WL_KEYBOARD_KEY_STATE_PRESSED)
                    close();
            }
        });
    s_closeListener = Event::bus()->m_events.window.close.listen([](PHLWINDOW window) {
        if (s.open && s.window.lock() == window)
            close();
    });
    s_stageListener = Event::bus()->m_events.render.stage.listen([](Event::SRenderStageEvent e) {
        // after the windows, so it covers them; under palkki and other top layers
        if (e.stage != RENDER_POST_WINDOWS || !s.open || !e.context || !e.monitor)
            return;
        if (!CBox{e.monitor->m_position, e.monitor->m_size}.intersection(s.box).empty())
            Render::IHyprRenderer::addPassElement(e.context->get(),
                                                  makeUnique<CMenuPassElement>());
    });
}

void ContextMenu::finish() {
    s.open = false;
    s.items.clear();
    s.textures.clear();
    s_buttonListener.reset();
    s_moveListener.reset();
    s_keyListener.reset();
    s_closeListener.reset();
    s_stageListener.reset();
    g_pHyprRenderer->context().m_pass.removeAllOfType("CPalkkiMenuPassElement");
}

void ContextMenu::open(PHLWINDOW window, std::vector<SItem> items) {
    close();
    if (items.empty())
        return;

    const auto mouse = g_pInputManager->getMouseCoordsInternal();
    int width = MIN_W;
    for (const auto &item : items)
        width = std::max(width, textWidth(item.label) + PAD_X * 2);
    width = std::min(width, MAX_W);
    const int height = PAD_Y * 2 + ROW_H * sc<int>(items.size());

    // at the cursor, flipped to its other side where the monitor ends
    CBox box = {mouse.x, mouse.y, sc<double>(width), sc<double>(height)};
    if (const auto monitor = Util::monitorAt(mouse)) {
        const auto end = monitor->m_position + monitor->m_size;
        if (box.x + box.w > end.x)
            box.x = std::max(monitor->m_position.x, mouse.x - box.w);
        if (box.y + box.h > end.y)
            box.y = std::max(monitor->m_position.y, mouse.y - box.h);
    }

    s.open = true;
    s.window = window;
    s.box = box;
    s.items = std::move(items);
    s.hover = rowAt(mouse);
    s.pressed = false;
    s.textures.clear();
    damage();
}

void ContextMenu::close() {
    if (!s.open)
        return;
    damage();
    s.open = false;
    s.window.reset();
    s.items.clear();
    s.textures.clear();
    s.hover = -1;
    s.pressed = false;
}
