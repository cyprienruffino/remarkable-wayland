project(
	'remarkable-wayland-appload',
	'c',
	version: '0.1.3',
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

# wlroots' headers include the protocols' server headers, which the
# compositor generates from wayland-protocols
wayland_scanner = find_program('wayland-scanner', native: true)
protocols_dir = wayland_protocols.get_variable('pkgdatadir')
protocol_headers = []
foreach p : [
	['xdg-shell', 'stable/xdg-shell/xdg-shell.xml'],
	['xdg-decoration-unstable-v1', 'unstable/xdg-decoration/xdg-decoration-unstable-v1.xml'],
]
	protocol_headers += custom_target(
		p[0] + '-protocol.h',
		input: protocols_dir / p[1],
		output: p[0] + '-protocol.h',
		command: [wayland_scanner, 'server-header', '@INPUT@', '@OUTPUT@'],
	)
endforeach

executable(
	'remarkable-wayland-appload',
	['src/main.c', 'src/input.c', 'src/qtfb.c', 'src/settings.c', protocol_headers],
	dependencies: [wlroots, wayland_server, xkbcommon, pixman, libdrm, rt],
	install: true,
)
