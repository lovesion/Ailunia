#include "render/scene/ring_node.h"

#include "render/backend/render_backend.h"

void RingNode::draw(RenderBackend& backend, const CustomDrawContext& context) const {
  auto style = m_style;
  style.fill.a *= context.opacity;
  style.track.a *= context.opacity;
  backend.drawRing(context, style);
}
