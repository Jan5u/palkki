project(
  'palkki',
  'c',
  version: '0.1.0',
  meson_version: '>=1.4.0',
  default_options: [
    'c_std=c23',
    'warning_level=2', # -Wall -Wextra
    'buildtype=debug',
    'b_ndebug=if-release',
  ],
)

fs = import('fs')

wayland_client = dependency('wayland-client')
freetype = dependency('freetype2')
fontconfig = dependency('fontconfig')
sdbus = dependency('libsystemd') # tray, Wi-Fi, battery, brightness: sd-bus
xkbcommon = dependency('xkbcommon') # the Wi-Fi password field
# audio; its headers' inline functions warn at our warning level
libpipewire = dependency('libpipewire-0.3', include_type: 'system')
libm = meson.get_compiler('c').find_library('m') # the drawn symbols' distances, volumes
gdk_pixbuf = dependency('gdk-pixbuf-2.0', required: false) # tray: themed icons (PNG, SVG)

# ---------- protocols ----------

wayland_scanner = find_program(
  dependency('wayland-scanner', native: true).get_variable('wayland_scanner'),
  native: true,
)
wl_protocols_dir = dependency('wayland-protocols', native: true).get_variable('pkgdatadir')

protocols = [
  wl_protocols_dir / 'stable/xdg-shell/xdg-shell.xml', # referenced by layer-shell
  wl_protocols_dir / 'stable/tablet/tablet-v2.xml', # referenced by cursor-shape
  wl_protocols_dir / 'staging/cursor-shape/cursor-shape-v1.xml',
  wl_protocols_dir / 'staging/ext-background-effect/ext-background-effect-v1.xml',
  wl_protocols_dir / 'staging/ext-workspace/ext-workspace-v1.xml',
  wl_protocols_dir / 'staging/ext-foreign-toplevel-list/ext-foreign-toplevel-list-v1.xml', # referenced by toplevel-mapping
  'protocol/wlr-layer-shell-unstable-v1.xml',
  'protocol/wlr-foreign-toplevel-management-unstable-v1.xml',
  'protocol/hyprland-toplevel-export-v1.xml',
  'protocol/hyprland-toplevel-mapping-v1.xml',
]

protocol_srcs = []
foreach xml : protocols
  name = fs.stem(xml)
  protocol_srcs += custom_target(
    name + '-client-protocol.h',
    input: xml,
    output: name + '-client-protocol.h',
    command: [wayland_scanner, 'client-header', '@INPUT@', '@OUTPUT@'],
  )
  protocol_srcs += custom_target(
    name + '-protocol.c',
    input: xml,
    output: name + '-protocol.c',
    command: [wayland_scanner, 'private-code', '@INPUT@', '@OUTPUT@'],
  )
endforeach

# ---------- palkki ----------

palkki = executable(
  'palkki',
  'src/main.c',
  'src/render.c',
  'src/tray.c',
  'src/config.c',
  'src/icons.c',
  'src/apps.c',
  'src/pins.c',
  'src/portal.c',
  'src/calendar.c',
  'src/util.c',
  'src/wifi.c',
  'src/battery.c',
  'src/audio.c',
  'src/brightness.c',
  'src/hypr.c',
  protocol_srcs,
  dependencies: [
    wayland_client,
    freetype,
    fontconfig,
    sdbus,
    xkbcommon,
    libpipewire,
    libm,
    gdk_pixbuf,
  ],
  c_args: gdk_pixbuf.found() ? ['-DHAVE_GDK_PIXBUF'] : [],
  install: true,
)

# matugen's config.toml points input_path at the installed copy
install_data('matugen/palkki-colors', install_dir: get_option('datadir') / 'palkki' / 'matugen')

# ---------- palkki-titlebars: Hyprland plugin (C++), see plugin/ ----------

hyprland = dependency('hyprland', required: get_option('titlebars'), include_type: 'system')
if hyprland.found() and add_languages('cpp', required: get_option('titlebars'), native: false)
  subdir('plugin')
endif

# ---------- helpers: ninja -C build run | valgrind | perf ----------

run_target('run', command: [palkki])

valgrind = find_program('valgrind', required: false)
if valgrind.found()
  run_target(
    'valgrind',
    command: [
      valgrind,
      '--leak-check=full',
      '--show-leak-kinds=all',
      '--track-origins=yes',
      palkki,
    ],
  )
endif

perf = find_program('perf', required: false)
if perf.found()
  run_target(
    'perf',
    command: [
      perf,
      'stat',
      '-B',
      '-e', 'cache-references,cache-misses,cycles,instructions,branches,faults,migrations',
      palkki,
    ],
  )
endif
