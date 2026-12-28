-- Hyprland config for a palkki desktop, installed by palkki's install.sh.
-- Every window floats, palkki is the taskbar, and windows get title bars from the
-- palkki-titlebars plugin. foot is the terminal, fuzzel the launcher, awww draws the wallpaper,
-- and matugen colors them all from it.
-- Hyprland's own options: https://wiki.hypr.land/configuring/
-- palkki's: its README (the plugin's options at the end).


------------------
---- MONITORS ----
------------------

-- every monitor at its preferred mode; name them for more control:
-- hl.monitor({ output = "DP-1", mode = "2560x1440@165", position = "0x0", scale = 1 })
-- (`hyprctl monitors` lists the names)
hl.monitor({
    output   = "",
    mode     = "preferred",
    position = "auto",
    scale    = "auto",
})


---------------------
---- MY PROGRAMS ----
---------------------

local terminal = "foot"
local menu     = "fuzzel"


-------------------
---- AUTOSTART ----
-------------------

hl.on("hyprland.start", function ()
  hl.exec_cmd("@PALKKI_BIN@")
  -- wallpaper: awww shows the image last set (palkki's "Change wallpaper…" or `wallpaper <image>`)
  hl.exec_cmd("awww-daemon")
  -- dark mode: GTK 4/libadwaita apps, and Firefox, Electron and Qt apps through the portal
  hl.exec_cmd("gsettings set org.gnome.desktop.interface color-scheme prefer-dark")
  -- the Hyprland portal (screen sharing, screenshots, palkki's file dialog) dies with the previous
  -- session and systemd gives up restarting it while no Hyprland runs: start it fresh for this one
  hl.exec_cmd("systemctl --user restart xdg-desktop-portal-hyprland")
  -- notifications
  hl.exec_cmd("dunst")
  -- polkit agent: the password dialog when an app asks for admin rights
  hl.exec_cmd("systemctl --user start hyprpolkitagent")
end)


-------------------------------
---- ENVIRONMENT VARIABLES ----
-------------------------------

local cursor_theme = "Breeze_Light"
local cursor_size  = "24"
hl.env("XCURSOR_THEME", cursor_theme)
hl.env("XCURSOR_SIZE",  cursor_size)
-- dates and times in another locale than LANG's (palkki's clock and calendar too), e.g.
-- Finnish (17.12.2026, weeks from Monday); the locale must be enabled in /etc/locale.gen:
-- hl.env("LC_TIME", "fi_FI.UTF-8")


-----------------------
---- LOOK AND FEEL ----
-----------------------

hl.config({
    general = {
        gaps_in  = 5,
        gaps_out = 20,

        -- the title bars and shadows mark the windows
        border_size = 0,

        -- drag a window's edges (and the strip above its title bar) to resize it
        resize_on_border = true,

        allow_tearing = false,
        layout = "dwindle",
    },

    decoration = {
        -- palkki's corner_radius matches it
        rounding       = 10,
        rounding_power = 2,

        active_opacity   = 1.0,
        inactive_opacity = 1.0,

        shadow = {
            enabled      = true,
            range        = 20,
            render_power = 3,
            color        = 0x55000000,
        },

        blur = {
            enabled  = true,
            size     = 3,
            passes   = 1,
            vibrancy = 0.1696,
            popups   = true, -- windows' popups; palkki's need the palkki-popup-blur layer rule below
        },
    },

    animations = {
        enabled = true,
    },
})

-- Hyprland's default curves and animations
hl.curve("easeOutQuint",   { type = "bezier", points = { {0.23, 1},    {0.32, 1}    } })
hl.curve("easeInOutCubic", { type = "bezier", points = { {0.65, 0.05}, {0.36, 1}    } })
hl.curve("linear",         { type = "bezier", points = { {0, 0},       {1, 1}       } })
hl.curve("almostLinear",   { type = "bezier", points = { {0.5, 0.5},   {0.75, 1}    } })
hl.curve("quick",          { type = "bezier", points = { {0.15, 0},    {0.1, 1}     } })
hl.curve("easy",           { type = "spring", mass = 1, stiffness = 238.1191, damping = 24.21279333 })

hl.animation({ leaf = "global",        enabled = true,  speed = 10,   bezier = "default" })
hl.animation({ leaf = "border",        enabled = true,  speed = 5.39, bezier = "easeOutQuint" })
hl.animation({ leaf = "windows",       enabled = true,  speed = 4.79, spring = "easy" })
hl.animation({ leaf = "windowsIn",     enabled = true,  speed = 4.1,  spring = "easy",         style = "popin 87%" })
hl.animation({ leaf = "windowsOut",    enabled = true,  speed = 1.49, bezier = "linear",       style = "popin 87%" })
hl.animation({ leaf = "fadeIn",        enabled = true,  speed = 1.73, bezier = "almostLinear" })
hl.animation({ leaf = "fadeOut",       enabled = true,  speed = 1.46, bezier = "almostLinear" })
hl.animation({ leaf = "fade",          enabled = true,  speed = 3.03, bezier = "quick" })
hl.animation({ leaf = "layers",        enabled = true,  speed = 3.81, bezier = "easeOutQuint" })
hl.animation({ leaf = "layersIn",      enabled = true,  speed = 4,    bezier = "easeOutQuint", style = "fade" })
hl.animation({ leaf = "layersOut",     enabled = true,  speed = 1.5,  bezier = "linear",       style = "fade" })
hl.animation({ leaf = "fadeLayersIn",  enabled = true,  speed = 1.79, bezier = "almostLinear" })
hl.animation({ leaf = "fadeLayersOut", enabled = true,  speed = 1.39, bezier = "almostLinear" })
hl.animation({ leaf = "workspaces",    enabled = true,  speed = 1.94, bezier = "almostLinear", style = "fade" })
hl.animation({ leaf = "workspacesIn",  enabled = true,  speed = 1.21, bezier = "almostLinear", style = "fade" })
hl.animation({ leaf = "workspacesOut", enabled = true,  speed = 1.94, bezier = "almostLinear", style = "fade" })
hl.animation({ leaf = "zoomFactor",    enabled = true,  speed = 7,    bezier = "quick" })

hl.config({
    dwindle = {
        preserve_split = true,
    },
    misc = {
        force_default_wallpaper = 0,    -- awww draws the wallpaper
        disable_hyprland_logo   = true,
        focus_on_activate       = true, -- clicking a notification jumps to its app
    },
    layers = {
        allow_new_top_layers_over_existing_fullscreen = true,
    },
    -- dragging a maximized window keeps the cursor at the same spot on it
    binds = { drag_center_window = false },
    -- don't move the cursor to a window when it gets focus (taskbar clicks)
    cursor = { no_warps = true },
})


---------------
---- INPUT ----
---------------

hl.config({
    input = {
        kb_layout  = "us", -- your keyboard layout: "de", "fi", "fr", "us,ru", ...
        kb_variant = "",
        kb_options = "",
        numlock_by_default = true,

        follow_mouse = 2, -- click to focus, like a taskbar desktop; hovering only routes scrolling

        touchpad = {
            natural_scroll = false,
        },
    },
})

hl.gesture({
    fingers   = 3,
    direction = "horizontal",
    action    = "workspace",
})


---------------------
---- KEYBINDINGS ----
---------------------

-- Tapping Super on its own (pressed and released with no other key) opens or closes fuzzel
-- (it has no toggle flag of its own: close it if open, else open it). Apart from Alt+Tab, the
-- workspaces below and snapping with Super+arrows (with the plugin, at the end), everything else is
-- done with the mouse: palkki for windows and power, title bars to move, maximize and close.
local toggleMenu = "pkill -x " .. menu .. " || " .. menu
hl.bind("SUPER + Super_L", hl.dsp.exec_cmd(toggleMenu), { release = true })
hl.bind("SUPER + Super_R", hl.dsp.exec_cmd(toggleMenu), { release = true })

-- Alt+Tab and Alt+Shift+Tab cycle focus through the workspace's windows. Focus alone doesn't
-- raise a floating window, so each step also brings the newly focused one to the top. Hyprland
-- cycles in stacking order, which raising changes: forward takes the bottom window and raises
-- it, rotating the stack. Backward has to rotate the other way (sink the current window to the
-- bottom, then take the new top one); just raising the previous window would only swap the top
-- two.
local function cycleNext()
    hl.dispatch(hl.dsp.window.cycle_next({ next = true }))
    hl.dispatch(hl.dsp.window.bring_to_top())
end
local function cyclePrev()
    hl.dispatch(hl.dsp.window.alter_zorder({ mode = "bottom" }))
    hl.dispatch(hl.dsp.window.cycle_next({ next = false }))
    hl.dispatch(hl.dsp.window.bring_to_top())
end
hl.bind("ALT + Tab",         cycleNext, { repeating = true })
hl.bind("ALT + SHIFT + Tab", cyclePrev, { repeating = true })

-- Super+1-9 goes to a workspace, Super+Shift+1-9 takes the focused window there
for i = 1, 9 do
    hl.bind("SUPER + " .. i,         hl.dsp.focus({ workspace = i }))
    hl.bind("SUPER + SHIFT + " .. i, hl.dsp.window.move({ workspace = i }))
end

-- volume, brightness and media keys (wpctl, brightnessctl, playerctl)
hl.bind("XF86AudioRaiseVolume", hl.dsp.exec_cmd("wpctl set-volume -l 1 @DEFAULT_AUDIO_SINK@ 5%+"), { locked = true, repeating = true })
hl.bind("XF86AudioLowerVolume", hl.dsp.exec_cmd("wpctl set-volume @DEFAULT_AUDIO_SINK@ 5%-"),      { locked = true, repeating = true })
hl.bind("XF86AudioMute",        hl.dsp.exec_cmd("wpctl set-mute @DEFAULT_AUDIO_SINK@ toggle"),     { locked = true, repeating = true })
hl.bind("XF86AudioMicMute",     hl.dsp.exec_cmd("wpctl set-mute @DEFAULT_AUDIO_SOURCE@ toggle"),   { locked = true, repeating = true })
hl.bind("XF86MonBrightnessUp",  hl.dsp.exec_cmd("brightnessctl -n1% set 5%+"),                  { locked = true, repeating = true })
hl.bind("XF86MonBrightnessDown",hl.dsp.exec_cmd("brightnessctl -n1% set 5%-"),                  { locked = true, repeating = true })
hl.bind("XF86AudioNext",  hl.dsp.exec_cmd("playerctl next"),       { locked = true })
hl.bind("XF86AudioPause", hl.dsp.exec_cmd("playerctl play-pause"), { locked = true })
hl.bind("XF86AudioPlay",  hl.dsp.exec_cmd("playerctl play-pause"), { locked = true })
hl.bind("XF86AudioPrev",  hl.dsp.exec_cmd("playerctl previous"),   { locked = true })


--------------------------------
---- WINDOWS AND WORKSPACES ----
--------------------------------

-- every window floats, like on a classic desktop
hl.window_rule({
    name  = "float-all",
    match = { class = ".*" },
    float = true,
})

-- shadows only on floating windows
hl.window_rule({
    name      = "no-shadow-tiled",
    match     = { float = false },
    no_shadow = true,
})

-- fix some dragging issues with XWayland
hl.window_rule({
    name  = "fix-xwayland-drags",
    match = {
        class      = "^$",
        title      = "^$",
        xwayland   = true,
        float      = true,
        fullscreen = false,
        pin        = false,
    },
    no_focus = true,
})

-- palkki and its window thumbnail appear at once, with no fade
-- (rule patterns match the whole namespace: ^palkki alone would miss palkki-thumbnail)
hl.layer_rule({
    name    = "palkki-no-anim",
    match   = { namespace = "^palkki.*" },
    no_anim = true,
})

-- palkki's menus and calendar are popups of the bar's layer surface: Hyprland blurs a layer's
-- popups only with this rule (decoration.blur.popups covers windows' popups, not layers')
hl.layer_rule({
    name        = "palkki-popup-blur",
    match       = { namespace = "^palkki$" },
    blur_popups = true,
})

-- fuzzel and dunst's notifications are translucent like palkki: blur what's behind them
hl.layer_rule({
    name         = "fuzzel-blur",
    match        = { namespace = "^launcher$" },
    blur         = true,
    ignore_alpha = 0.1, -- skip the see-through rounded corners
})
hl.layer_rule({
    name         = "notifications-blur",
    match        = { namespace = "^notifications$" },
    blur         = true,
    ignore_alpha = 0.1,
})

-- palkki-titlebars begin
-- title bars for windows that don't draw their own, minimize, maximize and snapping.
-- Rebuild it after every Hyprland update: rerun palkki's install.sh.
hl.plugin.load("@PALKKI_PLUGIN@")

hl.config({ plugin = { palkki = {
    -- windows drop toward the bar when minimized and rise back when restored, in ms
    minimize_animation  = true,
    minimize_duration   = 250,
    unminimize_duration = 250,
    -- reopen apps' windows where they were; drop a window at a screen edge to snap it
    remember_positions  = true,
    snap_maximize       = true,
} } })

-- Super+Left/Right fills that half of the screen (pressed again: on to the next monitor), Super+Up
-- maximizes, Super+Down puts the window back where it was, or else minimizes it
hl.bind("SUPER + left",  function() hl.plugin.palkki.snap("left") end)
hl.bind("SUPER + right", function() hl.plugin.palkki.snap("right") end)
hl.bind("SUPER + up",    function() hl.plugin.palkki.snap("maximize") end)
hl.bind("SUPER + down",  function() hl.plugin.palkki.snap("restore") end)
-- palkki-titlebars end
