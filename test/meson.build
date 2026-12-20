# Used to test internal symbols
lib_wlr_internal = static_library(
	versioned_name + '-internal',
	objects: lib_wlr.extract_all_objects(recursive: false),
	dependencies: wlr_deps,
	include_directories: [wlr_inc],
	install: false,
)

if features.get('drm-backend')
	test(
		'drm_lease_v1',
		executable(
			'test-drm-lease-v1',
			[
				'test_drm_lease_v1.c',
				protocols_code['drm-lease-v1'],
				protocols_server_header['drm-lease-v1'],
			],
			dependencies: wlr_deps,
			include_directories: wlr_inc,
		),
	)
endif

if features.get('xwayland')
	test(
		'xwm',
		executable(
			'test-xwm',
			'test_xwm.c',
			link_with: lib_wlr_internal,
			dependencies: wlr_deps,
			include_directories: wlr_inc,
		),
	)
	test(
		'vulkan_dmabuf',
		executable(
			'test-vulkan-dmabuf',
			'test_vulkan_dmabuf.c',
			link_with: lib_wlr_internal,
			dependencies: wlr_deps,
			include_directories: wlr_inc,
		),
	)
endif

test(
	'xcursor',
	executable('test-xcursor', 'test_xcursor.c', dependencies: wlroots),
)

wayland_client_test_dep = dependency('wayland-client')
test(
	'transient_seat',
	executable(
		'test-transient-seat',
		[
			'test_transient_seat.c',
			protocols_code['ext-transient-seat-v1'],
			protocols_client_header['ext-transient-seat-v1'],
		],
		dependencies: [wlroots, wayland_client_test_dep],
	),
)

test(
	'virtual_keyboard',
	executable(
		'test-virtual-keyboard',
		[
			'test_virtual_keyboard.c',
			protocols_client_header['virtual-keyboard-unstable-v1'],
			protocols_code['virtual-keyboard-unstable-v1'],
		],
		dependencies: [wlroots, wayland_client_test_dep],
	),
)

test(
	'xdg_popup',
	executable(
		'test-xdg-popup',
		[
			'test_xdg_popup.c',
			protocols_code['xdg-shell'],
			protocols_client_header['xdg-shell'],
		],
		dependencies: [wlroots, wayland_client_test_dep],
	),
)

test(
	'kfx_hardening',
	executable(
		'test-kfx-hardening',
		[
			'test_kfx_hardening.c',
			protocols_code['wlr-screencopy-unstable-v1'],
			protocols_client_header['wlr-screencopy-unstable-v1'],
			protocols_code['wlr-export-dmabuf-unstable-v1'],
			protocols_client_header['wlr-export-dmabuf-unstable-v1'],
			protocols_code['ext-image-copy-capture-v1'],
			protocols_client_header['ext-image-copy-capture-v1'],
			protocols_code['ext-image-capture-source-v1'],
			protocols_client_header['ext-image-capture-source-v1'],
			protocols_code['ext-foreign-toplevel-list-v1'],
		],
		dependencies: [wlroots, wayland_client_test_dep],
	),
)

test(
	'tearing_control_v1',
	executable(
		'test-tearing-control-v1',
		[
			'test_tearing_control_v1.c',
			protocols_code['tearing-control-v1'],
			protocols_client_header['tearing-control-v1'],
		],
		dependencies: [wlroots, wayland_client_test_dep],
	),
)

test(
	'screencopy',
	executable(
		'test-screencopy',
		'test_screencopy.c',
		link_with: lib_wlr_internal,
		dependencies: wlr_deps,
		include_directories: wlr_inc,
	),
)

test(
	'kfx_scene_damage',
	executable(
		'test-kfx-scene-damage',
		'test_kfx_scene_damage.c',
		dependencies: [wlroots, pixman],
	),
)

test(
	'kfx_scanout',
	executable(
		'test-kfx-scanout',
		'test_kfx_scanout.c',
		link_with: lib_wlr_internal,
		dependencies: wlr_deps,
		include_directories: wlr_inc,
	),
)

test(
	'layer_shell',
	executable(
		'test-layer-shell',
		[
			'test_layer_shell.c',
			protocols_code['xdg-shell'],
			protocols_client_header['xdg-shell'],
			protocols_code['wlr-layer-shell-unstable-v1'],
			protocols_client_header['wlr-layer-shell-unstable-v1'],
		],
		dependencies: [wlroots, wayland_client_test_dep],
	),
)
