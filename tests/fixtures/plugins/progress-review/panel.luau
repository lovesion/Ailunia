--!nonstrict
-- Zero, partial, full, non-square, translucent and invisible rings.
local function ring(progress, width, opacity)
  return ui.ring({
    progress = progress,
    width = width,
    height = 72,
    thickness = 9,
    fill = "#ffc246",
    track = "#43567a",
    opacity = opacity,
  })
end

panel.render(ui.column({
  width = 520,
  height = 238,
  fill = "#101628",
  gap = 20,
  paddingH = 20,
  paddingV = 20,
}, {
  ui.row({ align = "center", gap = 24 }, {
    ring(0, 72, 1), ring(0.25, 72, 1), ring(0.5, 72, 1), ring(0.75, 72, 1), ring(1, 72, 1),
  }),
  ui.row({ align = "center", gap = 24 }, {
    ring(0.125, 96, 1), ring(0.42, 72, 0.5), ring(0.85, 120, 1), ring(1, 72, 0),
  }),
}))
