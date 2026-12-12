#pragma once

#include "render/core/color.h"

#include <span>

struct CustomDrawContext;

// Control points in local logical pixels. Scroll is a translation, kept out
// of the path so a renderer can reuse its raster between data updates.
struct CubicSegment {
  float x0, y0, x1, y1, x2, y2, x3, y3;
};

struct CurveDraw {
  std::span<const CubicSegment> segments;
  float scrollX;
  float baseline;
  float lineWidth;
  float fillOpacity;
  Color color;
};

class CurveBackend {
public:
  virtual ~CurveBackend() = default;
  virtual void drawCurve(const CustomDrawContext& context, const CurveDraw& curve) = 0;
};
