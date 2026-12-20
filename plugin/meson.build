# palkki-titlebars: Hyprland plugin, loaded with hl.plugin.load(".../palkki-titlebars.so").
# Hyprland plugins are C++ and must be built against the exact Hyprland that loads them:
# rebuild after every Hyprland update.

cpp = meson.get_compiler('cpp')

# lets the .so be unloaded and reloaded in place (g++ marks some symbols unique otherwise)
# Hyprland's render structs are meant to be filled with designated initializers
plugin_args = cpp.get_supported_arguments('-fno-gnu-unique', '-Wno-narrowing', '-Wno-missing-field-initializers')

shared_module(
  'palkki-titlebars',
  'main.cpp',
  'TitleBar.cpp',
  'TitleBarPass.cpp',
  'DecorationMode.cpp',
  'WindowMemory.cpp',
  'SnapMaximize.cpp',
  'EdgeBarrier.cpp',
  'Minimize.cpp',
  'FullscreenFocus.cpp',
  'PalkkiConfig.cpp',
  'ContextMenu.cpp',
  'HiddenBars.cpp',
  'XMoveResize.cpp',
  'KeepClear.cpp',
  'Maximize.cpp',
  'BorderResize.cpp',
  'Util.cpp',
  name_prefix: '',
  cpp_args: plugin_args,
  override_options: ['cpp_std=c++23'],
  dependencies: [
    hyprland,
    dependency('pixman-1', include_type: 'system'),
    dependency('pangocairo', include_type: 'system'),
    dependency('libdrm', include_type: 'system'),
    dependency('libinput', include_type: 'system'),
    dependency('wayland-server', include_type: 'system'),
    dependency('xkbcommon', include_type: 'system'),
  ],
  install: true,
  install_dir: get_option('libdir') / 'palkki',
)
