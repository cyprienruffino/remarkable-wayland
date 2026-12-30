project(
	'remarkable-wayland',
	'c',
	version: '0.1.0',
	license: 'MIT',
	meson_version: '>=0.60.0',
	default_options: ['c_std=c11', 'warning_level=2', 'werror=true'],
)

add_project_arguments(
	'-DWLR_USE_UNSTABLE',
	'-Wno-unused-parameter',
	language: 'c',
)

wlroots = dependency('wlroots-0.19')
wayland_server = dependency('wayland-server')
wayland_protocols = dependency('wayland-protocols')
xkbcommon = dependency('xkbcommon')
pixman = dependency('pixman-1')
libdrm = dependency('libdrm').partial_dependency(compile_args: true, includes: true)
rt = meson.get_compiler('c').find_library('rt', required: false)

# wlroots' headers include xdg-shell's server header, which the
# compositor generates from wayland-protocols
wayland_scanner = find_program('wayland-scanner', native: true)
xdg_shell_header = custom_target(
	'xdg-shell-protocol.h',
	input: wayland_protocols.get_variable('pkgdatadir') / 'stable/xdg-shell/xdg-shell.xml',
	output: 'xdg-shell-protocol.h',
	command: [wayland_scanner, 'server-header', '@INPUT@', '@OUTPUT@'],
)

executable(
	'remarkable-wayland',
	['src/main.c', 'src/input.c', 'src/qtfb.c', xdg_shell_header],
	dependencies: [wlroots, wayland_server, xkbcommon, pixman, libdrm, rt],
	install: true,
)
