#include "TitleBarPass.hpp"

#include <hyprland/src/render/OpenGL.hpp>
#include <hyprland/src/render/Renderer.hpp>

#include "TitleBar.hpp"

CTitleBarPassElement::CTitleBarPassElement(CTitleBar *bar, float alpha)
    : m_bar(bar), m_alpha(alpha) {}

std::vector<UP<IPassElement>> CTitleBarPassElement::draw(Render::CRenderContext &ctx) {
    m_bar->renderPass(ctx, ctx.m_data.pMonitor.lock(), m_alpha);
    return {};
}

bool CTitleBarPassElement::needsLiveBlur(Render::CRenderContext &) { return false; }

bool CTitleBarPassElement::needsPrecomputeBlur(Render::CRenderContext &) { return false; }

std::optional<CBox> CTitleBarPassElement::boundingBox(Render::CRenderContext &ctx) {
    // Padded like hyprbars does: a tight box makes occlusion culling too eager.
    return m_bar->assignedBoxGlobal().translate(-ctx.m_data.pMonitor->m_position).expand(10);
}
