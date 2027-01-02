project(
	'remarkable-wayland-appload-launcher',
	'c',
	version: '0.1.3',
	license: 'MIT',
	default_options: ['c_std=c11', 'warning_level=2', 'werror=true'],
)

add_project_arguments('-Wno-unused-parameter', language: 'c')

executable(
	'remarkable-wayland-appload-launcher',
	['launcher.c', 'settings.c'],
	dependencies: [dependency('gtk4'), dependency('gio-unix-2.0')],
	install: true,
)
