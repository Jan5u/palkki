#pragma once

#include <hyprland/src/render/pass/PassElement.hpp>

class CTitleBar;

// Render pass element: Hyprland draws decorations by queueing elements like this one
// during draw() and running them later in the frame.
class CTitleBarPassElement : public IPassElement {
  public:
    CTitleBarPassElement(CTitleBar *bar, float alpha);
    virtual ~CTitleBarPassElement() = default;

    virtual std::vector<UP<IPassElement>> draw(Render::CRenderContext &ctx) override;
    virtual bool needsLiveBlur(Render::CRenderContext &) override;
    virtual bool needsPrecomputeBlur(Render::CRenderContext &) override;
    virtual std::optional<CBox> boundingBox(Render::CRenderContext &ctx) override;

    virtual const char *passName() override { return "CTitleBarPassElement"; }

    virtual ePassElementType type() override { return EK_CUSTOM; }

  private:
    CTitleBar *m_bar = nullptr;
    float m_alpha = 1.F;
};
