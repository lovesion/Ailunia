--!nonstrict
-- At 2x the mint line needs more than 1024 pixels vertically.
-- The purple reference should still end at 0.6, not the extrapolated 0.8.
panel.render(ui.column({
    width = 764, height = 644, paddingH = 18, paddingV = 18, fill = "#171925",
}, {
    ui.row({ width = 728, height = 604 }, {
        ui.graph({
            width = 320, height = 600, values = {0, 0, 0, 1, 0, 1, 0, 0.6},
            color = "#70e6cc", lineWidth = 2, fillOpacity = 0.15,
        }),
        ui.graph({
            width = 320, height = 100, values = {0, 0, 0.2, 0.6},
            color = "#ed99f2", lineWidth = 2, fillOpacity = 0.15,
        }),
    }),
}))
