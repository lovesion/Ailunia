--!nonstrict
-- Two independent signals in a 945 px plot at 1.25x.
-- The original tile split crossed its right-hand peaks.
local rx = {}
local tx = {}
for i = 0, 48 do
    local x = i / 48
    table.insert(rx, 0.18 + 0.54 * math.sin(7 * x) ^ 2 + 0.11 * math.cos(39 * x))
    table.insert(tx, 0.12 + 0.64 * math.cos(9 * x) ^ 2 + 0.08 * math.sin(25 * x))
end
panel.render(ui.column({
    width = 796, height = 144, paddingH = 20, paddingV = 20, fill = "#171925",
}, {
    ui.graph({
        width = 756, height = 104, values = rx, values2 = tx,
        color = "#ed99f2", color2 = "#70e6cc", lineWidth = 1.5, fillOpacity = 0.15,
    }),
}))
