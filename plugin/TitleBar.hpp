#pragma once

#include <hyprland/src/devices/IPointer.hpp>
#include <hyprland/src/helpers/signal/Signal.hpp>
#include <hyprland/src/helpers/time/Time.hpp>
#include <hyprland/src/render/Texture.hpp>
#include <hyprland/src/render/decorations/IHyprWindowDecoration.hpp>

#include <functional>
#include <string>

namespace Event {
struct SCallbackInfo;
}

class CTitleBar : public IHyprWindowDecoration {
  public:
    enum class eButton : uint8_t { NONE, CLOSE, MAXIMIZE, MINIMIZE };

    explicit CTitleBar(PHLWINDOW window);
    virtual ~CTitleBar();

    virtual SDecorationPositioningInfo getPositioningInfo() override;
    virtual void onPositioningReply(const SDecorationPositioningReply &reply) override;
    virtual void draw(Render::CRenderContext &ctx, PHLMONITOR monitor, const float &a,
                      const Render::SWindowRenderPresentation &presentation) override;
    virtual eDecorationType getDecorationType() override;
    virtual void updateWindow(PHLWINDOW window) override;
    virtual void damageEntire() override;
    virtual eDecorationLayer getDecorationLayer() override;
    virtual uint64_t getDecorationFlags() override;
    virtual std::string getDisplayName() override;

    // fn(bar) for every bar alive
    static void forEach(const std::function<void(CTitleBar &)> &fn);

    PHLWINDOW owner() const;
    CBox assignedBoxGlobal();
    void renderPass(Render::CRenderContext &ctx, PHLMONITOR monitor, float a);

    // Re-reads whether the window wants a bar, and moves the window down or up if that changed.
    void refreshVisibility();
    void startMove(); // begins a move drag of the window, as dragging the bar does
    // Takes this window's bar away until it closes (the right-click menu's "Hide title bar").
    void hideForWindow();
    void onConfigReloaded();

    WP<CTitleBar> m_self;

  private:
    bool shouldShow();
    bool excluded(PHLWINDOW window);
    bool inputIsValid();
    Vector2D cursorRelativeToBar();
    static bool inBar(const Vector2D &coords, const CBox &bar);
    void focusAndRaise(PHLWINDOW window);
    void releaseEdgeCursor();
    // where the window's workspace is drawn: shifted while it slides in or out, unless pinned
    static Vector2D renderOffset(PHLWINDOW window);
    CBox buttonBox(eButton button, double barWidth);
    eButton buttonAt(const Vector2D &coords, double barWidth);
    void toggleMaximize();
    void openMenu();

    void onMouseButton(Event::SCallbackInfo &info, const IPointer::SButtonEvent &e);
    void onMouseMove();
    bool startTopEdgeResize(Event::SCallbackInfo &info, PHLWINDOW window, const Vector2D &coords,
                            double barWidth);
    // the edge (top, or a top corner) of the resize band above and beside the bar at coords,
    // 0 if none
    uint8_t topEdgeAt(PHLWINDOW window, const Vector2D &coords, const Vector2D &barSize);
    void updateEdgeCursor();
    void endDrag();

    PHLWINDOWREF m_window;
    CBox m_assignedBox;
    bool m_hidden = true;
    bool m_hiddenByUser = false; // from the right-click menu

    SP<Render::ITexture> m_titleTex;
    std::string m_titleTexText;
    CHyprColor m_titleTexColor;
    int m_titleTexSize = 0;
    int m_titleTexWidth = 0;

    eButton m_hovered = eButton::NONE;
    bool m_cancelledDown = false;
    bool m_dragPending = false;
    bool m_dragging = false;
    Time::steady_tp m_lastDown = Time::steadyNow();

    CHyprSignalListener m_mouseButtonListener;
    CHyprSignalListener m_mouseMoveListener;
};
