#include <assert.h>
#include <poll.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>
#include <wayland-client-core.h>
#include <wayland-client-protocol.h>
#include <wayland-server-core.h>
#include <wlr/backend/headless.h>
#include <wlr/kfx/kfx.h>
#include <wlr/render/allocator.h>
#include <wlr/render/color.h>
#include <wlr/render/pixman.h>
#include <wlr/types/wlr_export_dmabuf_v1.h>
#include <wlr/types/wlr_ext_image_capture_source_v1.h>
#include <wlr/types/wlr_ext_image_copy_capture_v1.h>
#include <wlr/types/wlr_output.h>
#include <wlr/types/wlr_scene.h>
#include <wlr/types/wlr_screencopy_v1.h>

#include "ext-image-capture-source-v1-client-protocol.h"
#include "ext-image-copy-capture-v1-client-protocol.h"
#include "wlr-export-dmabuf-unstable-v1-client-protocol.h"
#include "wlr-screencopy-unstable-v1-client-protocol.h"

struct client_state {
	struct wl_display *display;
	struct wl_registry *registry;
	struct wl_output *output;
	struct zwlr_screencopy_manager_v1 *screencopy_mgr;
	struct zwlr_export_dmabuf_manager_v1 *export_dmabuf_mgr;
	struct ext_image_copy_capture_manager_v1 *copy_capture_mgr;
	struct ext_output_image_capture_source_manager_v1 *output_source_mgr;
};

struct sc_frame_state {
	bool got_buffer;
	bool got_failed;
};

struct dmabuf_frame_state {
	bool got_cancel;
	uint32_t cancel_reason;
};

struct copy_session_state {
	bool got_done;
	bool got_stopped;
};

struct copy_frame_state {
	bool got_failed;
	uint32_t failure_reason;
};

static void sync_handle_done(void *data, struct wl_callback *cb, uint32_t serial) {
	bool *done = data;
	*done = true;
	wl_callback_destroy(cb);
}

static const struct wl_callback_listener sync_listener = {
	.done = sync_handle_done,
};

static void pump_roundtrip(struct wl_display *server_display,
		struct wl_display *client_display) {
	struct wl_callback *cb = wl_display_sync(client_display);
	assert(cb != NULL);

	bool done = false;
	wl_callback_add_listener(cb, &sync_listener, &done);

	struct wl_event_loop *loop = wl_display_get_event_loop(server_display);
	while (!done) {
		assert(wl_display_flush(client_display) >= 0);
		assert(wl_event_loop_dispatch(loop, 0) >= 0);
		wl_display_flush_clients(server_display);

		while (wl_display_prepare_read(client_display) != 0) {
			assert(wl_display_dispatch_pending(client_display) >= 0);
		}
		struct pollfd pfd = {
			.fd = wl_display_get_fd(client_display),
			.events = POLLIN,
		};
		if (poll(&pfd, 1, 10) > 0) {
			assert(wl_display_read_events(client_display) == 0);
			assert(wl_display_dispatch_pending(client_display) >= 0);
		} else {
			wl_display_cancel_read(client_display);
		}
	}
}

static void registry_global(void *data, struct wl_registry *registry,
		uint32_t name, const char *interface, uint32_t version) {
	struct client_state *c = data;
	if (strcmp(interface, wl_output_interface.name) == 0) {
		c->output = wl_registry_bind(registry, name, &wl_output_interface, 1);
	} else if (strcmp(interface, zwlr_screencopy_manager_v1_interface.name) == 0) {
		c->screencopy_mgr = wl_registry_bind(registry, name,
			&zwlr_screencopy_manager_v1_interface, version < 3 ? version : 3);
	} else if (strcmp(interface, zwlr_export_dmabuf_manager_v1_interface.name) == 0) {
		c->export_dmabuf_mgr = wl_registry_bind(registry, name,
			&zwlr_export_dmabuf_manager_v1_interface, 1);
	} else if (strcmp(interface, ext_image_copy_capture_manager_v1_interface.name) == 0) {
		c->copy_capture_mgr = wl_registry_bind(registry, name,
			&ext_image_copy_capture_manager_v1_interface, 1);
	} else if (strcmp(interface, ext_output_image_capture_source_manager_v1_interface.name) == 0) {
		c->output_source_mgr = wl_registry_bind(registry, name,
			&ext_output_image_capture_source_manager_v1_interface, 1);
	}
}

static void registry_global_remove(void *data, struct wl_registry *registry,
		uint32_t name) {
}

static const struct wl_registry_listener registry_listener = {
	.global = registry_global,
	.global_remove = registry_global_remove,
};

static void sc_buffer(void *data, struct zwlr_screencopy_frame_v1 *frame,
		uint32_t format, uint32_t width, uint32_t height, uint32_t stride) {
	struct sc_frame_state *s = data;
	s->got_buffer = true;
}

static void sc_flags(void *data, struct zwlr_screencopy_frame_v1 *frame,
		uint32_t flags) {
}

static void sc_ready(void *data, struct zwlr_screencopy_frame_v1 *frame,
		uint32_t tv_sec_hi, uint32_t tv_sec_lo, uint32_t tv_nsec) {
}

static void sc_failed(void *data, struct zwlr_screencopy_frame_v1 *frame) {
	struct sc_frame_state *s = data;
	s->got_failed = true;
}

static void sc_damage(void *data, struct zwlr_screencopy_frame_v1 *frame,
		uint32_t x, uint32_t y, uint32_t width, uint32_t height) {
}

static void sc_linux_dmabuf(void *data, struct zwlr_screencopy_frame_v1 *frame,
		uint32_t format, uint32_t width, uint32_t height) {
}

static void sc_buffer_done(void *data, struct zwlr_screencopy_frame_v1 *frame) {
}

static const struct zwlr_screencopy_frame_v1_listener sc_frame_listener = {
	.buffer = sc_buffer,
	.flags = sc_flags,
	.ready = sc_ready,
	.failed = sc_failed,
	.damage = sc_damage,
	.linux_dmabuf = sc_linux_dmabuf,
	.buffer_done = sc_buffer_done,
};

static void dmabuf_frame(void *data, struct zwlr_export_dmabuf_frame_v1 *frame,
		uint32_t width, uint32_t height, uint32_t offset_x, uint32_t offset_y,
		uint32_t buffer_flags, uint32_t flags, uint32_t format,
		uint32_t mod_high, uint32_t mod_low, uint32_t num_objects) {
}

static void dmabuf_object(void *data, struct zwlr_export_dmabuf_frame_v1 *frame,
		uint32_t index, int32_t fd, uint32_t size, uint32_t offset,
		uint32_t stride, uint32_t plane_index) {
	close(fd);
}

static void dmabuf_ready(void *data, struct zwlr_export_dmabuf_frame_v1 *frame,
		uint32_t tv_sec_hi, uint32_t tv_sec_lo, uint32_t tv_nsec) {
}

static void dmabuf_cancel(void *data, struct zwlr_export_dmabuf_frame_v1 *frame,
		uint32_t reason) {
	struct dmabuf_frame_state *s = data;
	s->got_cancel = true;
	s->cancel_reason = reason;
}

static const struct zwlr_export_dmabuf_frame_v1_listener dmabuf_frame_listener = {
	.frame = dmabuf_frame,
	.object = dmabuf_object,
	.ready = dmabuf_ready,
	.cancel = dmabuf_cancel,
};

static void session_buffer_size(void *data,
		struct ext_image_copy_capture_session_v1 *session,
		uint32_t width, uint32_t height) {
}

static void session_shm_format(void *data,
		struct ext_image_copy_capture_session_v1 *session, uint32_t format) {
}

static void session_dmabuf_device(void *data,
		struct ext_image_copy_capture_session_v1 *session,
		struct wl_array *device) {
}

static void session_dmabuf_format(void *data,
		struct ext_image_copy_capture_session_v1 *session,
		uint32_t format, struct wl_array *modifiers) {
}

static void session_done(void *data,
		struct ext_image_copy_capture_session_v1 *session) {
	struct copy_session_state *s = data;
	s->got_done = true;
}

static void session_stopped(void *data,
		struct ext_image_copy_capture_session_v1 *session) {
	struct copy_session_state *s = data;
	s->got_stopped = true;
}

static const struct ext_image_copy_capture_session_v1_listener session_listener = {
	.buffer_size = session_buffer_size,
	.shm_format = session_shm_format,
	.dmabuf_device = session_dmabuf_device,
	.dmabuf_format = session_dmabuf_format,
	.done = session_done,
	.stopped = session_stopped,
};

static void copy_frame_transform(void *data,
		struct ext_image_copy_capture_frame_v1 *frame, uint32_t transform) {
}

static void copy_frame_damage(void *data,
		struct ext_image_copy_capture_frame_v1 *frame,
		int32_t x, int32_t y, int32_t width, int32_t height) {
}

static void copy_frame_presentation_time(void *data,
		struct ext_image_copy_capture_frame_v1 *frame,
		uint32_t tv_sec_hi, uint32_t tv_sec_lo, uint32_t tv_nsec) {
}

static void copy_frame_ready(void *data,
		struct ext_image_copy_capture_frame_v1 *frame) {
}

static void copy_frame_failed(void *data,
		struct ext_image_copy_capture_frame_v1 *frame, uint32_t reason) {
	struct copy_frame_state *s = data;
	s->got_failed = true;
	s->failure_reason = reason;
}

static const struct ext_image_copy_capture_frame_v1_listener copy_frame_listener = {
	.transform = copy_frame_transform,
	.damage = copy_frame_damage,
	.presentation_time = copy_frame_presentation_time,
	.ready = copy_frame_ready,
	.failed = copy_frame_failed,
};

static void test_capture_blocked(void) {
	struct wl_display *server_display = wl_display_create();
	assert(server_display != NULL);

	struct wl_event_loop *loop = wl_display_get_event_loop(server_display);
	struct wlr_backend *backend = wlr_headless_backend_create(loop);
	assert(backend != NULL);

	struct wlr_renderer *renderer = wlr_pixman_renderer_create();
	assert(renderer != NULL);

	struct wlr_allocator *allocator = wlr_allocator_autocreate(backend, renderer);
	assert(allocator != NULL);

	struct wlr_output *output = wlr_headless_add_output(backend, 128, 128);
	assert(output != NULL);
	assert(wlr_output_init_render(output, allocator, renderer));

	struct wlr_output_state state;
	wlr_output_state_init(&state);
	wlr_output_state_set_enabled(&state, true);
	assert(wlr_output_commit_state(output, &state));
	wlr_output_state_finish(&state);

	wlr_output_create_global(output, server_display);

	assert(wlr_screencopy_manager_v1_create(server_display) != NULL);
	assert(wlr_export_dmabuf_manager_v1_create(server_display) != NULL);
	assert(wlr_ext_image_copy_capture_manager_v1_create(server_display, 1) != NULL);
	assert(wlr_ext_output_image_capture_source_manager_v1_create(server_display, 1) != NULL);

	int fds[2];
	assert(socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, fds) == 0);
	struct wl_client *server_client = wl_client_create(server_display, fds[0]);
	assert(server_client != NULL);

	struct client_state c = {0};
	c.display = wl_display_connect_to_fd(fds[1]);
	assert(c.display != NULL);
	c.registry = wl_display_get_registry(c.display);
	wl_registry_add_listener(c.registry, &registry_listener, &c);
	pump_roundtrip(server_display, c.display);

	assert(c.output != NULL);
	assert(c.screencopy_mgr != NULL);
	assert(c.export_dmabuf_mgr != NULL);
	assert(c.copy_capture_mgr != NULL);
	assert(c.output_source_mgr != NULL);
	assert(!wlr_kfx_output_is_capture_blocked(output));

	// 1. Start active captures BEFORE blocking
	struct sc_frame_state sc1 = {0};
	struct zwlr_screencopy_frame_v1 *sc_frame1 =
		zwlr_screencopy_manager_v1_capture_output(c.screencopy_mgr, 0, c.output);
	zwlr_screencopy_frame_v1_add_listener(sc_frame1, &sc_frame_listener, &sc1);

	struct dmabuf_frame_state dm1 = {0};
	struct zwlr_export_dmabuf_frame_v1 *dm_frame1 =
		zwlr_export_dmabuf_manager_v1_capture_output(c.export_dmabuf_mgr, 0, c.output);
	zwlr_export_dmabuf_frame_v1_add_listener(dm_frame1, &dmabuf_frame_listener, &dm1);

	struct ext_image_capture_source_v1 *ext_src1 =
		ext_output_image_capture_source_manager_v1_create_source(c.output_source_mgr, c.output);
	struct copy_session_state sess1_st = {0};
	struct ext_image_copy_capture_session_v1 *sess1 =
		ext_image_copy_capture_manager_v1_create_session(c.copy_capture_mgr, ext_src1, 0);
	ext_image_copy_capture_session_v1_add_listener(sess1, &session_listener, &sess1_st);
	struct copy_frame_state cf1_st = {0};
	struct ext_image_copy_capture_frame_v1 *cf1 =
		ext_image_copy_capture_session_v1_create_frame(sess1);
	ext_image_copy_capture_frame_v1_add_listener(cf1, &copy_frame_listener, &cf1_st);

	pump_roundtrip(server_display, c.display);
	assert(sc1.got_buffer && !sc1.got_failed);
	assert(!dm1.got_cancel);
	assert(sess1_st.got_done && !sess1_st.got_stopped);
	assert(!cf1_st.got_failed);

	// 2. Transition output to capture-blocked: all active frames/sessions must fail/stop
	wlr_kfx_output_set_capture_blocked(output, true);
	assert(wlr_kfx_output_is_capture_blocked(output));
	pump_roundtrip(server_display, c.display);

	assert(sc1.got_failed);
	assert(dm1.got_cancel);
	assert(dm1.cancel_reason == ZWLR_EXPORT_DMABUF_FRAME_V1_CANCEL_REASON_PERMANENT);
	assert(cf1_st.got_failed);
	assert(cf1_st.failure_reason == EXT_IMAGE_COPY_CAPTURE_FRAME_V1_FAILURE_REASON_STOPPED);
	assert(sess1_st.got_stopped);

	zwlr_screencopy_frame_v1_destroy(sc_frame1);
	zwlr_export_dmabuf_frame_v1_destroy(dm_frame1);
	ext_image_copy_capture_frame_v1_destroy(cf1);
	ext_image_copy_capture_session_v1_destroy(sess1);

	// 3. New capture requests from already-bound managers while blocked must fail/stop
	struct sc_frame_state sc2 = {0};
	struct zwlr_screencopy_frame_v1 *sc_frame2 =
		zwlr_screencopy_manager_v1_capture_output(c.screencopy_mgr, 0, c.output);
	zwlr_screencopy_frame_v1_add_listener(sc_frame2, &sc_frame_listener, &sc2);

	struct dmabuf_frame_state dm2 = {0};
	struct zwlr_export_dmabuf_frame_v1 *dm_frame2 =
		zwlr_export_dmabuf_manager_v1_capture_output(c.export_dmabuf_mgr, 0, c.output);
	zwlr_export_dmabuf_frame_v1_add_listener(dm_frame2, &dmabuf_frame_listener, &dm2);

	struct copy_session_state sess2_st = {0};
	struct ext_image_copy_capture_session_v1 *sess2 =
		ext_image_copy_capture_manager_v1_create_session(c.copy_capture_mgr, ext_src1, 0);
	ext_image_copy_capture_session_v1_add_listener(sess2, &session_listener, &sess2_st);

	struct ext_image_capture_source_v1 *ext_src2 =
		ext_output_image_capture_source_manager_v1_create_source(c.output_source_mgr, c.output);
	struct copy_session_state sess3_st = {0};
	struct ext_image_copy_capture_session_v1 *sess3 =
		ext_image_copy_capture_manager_v1_create_session(c.copy_capture_mgr, ext_src2, 0);
	ext_image_copy_capture_session_v1_add_listener(sess3, &session_listener, &sess3_st);

	pump_roundtrip(server_display, c.display);
	assert(!sc2.got_buffer && sc2.got_failed);
	assert(dm2.got_cancel);
	assert(!sess2_st.got_done && sess2_st.got_stopped);
	assert(!sess3_st.got_done && sess3_st.got_stopped);

	zwlr_screencopy_frame_v1_destroy(sc_frame2);
	zwlr_export_dmabuf_frame_v1_destroy(dm_frame2);
	ext_image_copy_capture_session_v1_destroy(sess2);
	ext_image_copy_capture_session_v1_destroy(sess3);
	ext_image_capture_source_v1_destroy(ext_src1);
	ext_image_capture_source_v1_destroy(ext_src2);

	// 4. Unblock and verify capture works again
	wlr_kfx_output_set_capture_blocked(output, false);
	assert(!wlr_kfx_output_is_capture_blocked(output));

	struct sc_frame_state sc3 = {0};
	struct zwlr_screencopy_frame_v1 *sc_frame3 =
		zwlr_screencopy_manager_v1_capture_output(c.screencopy_mgr, 0, c.output);
	zwlr_screencopy_frame_v1_add_listener(sc_frame3, &sc_frame_listener, &sc3);

	struct ext_image_capture_source_v1 *ext_src3 =
		ext_output_image_capture_source_manager_v1_create_source(c.output_source_mgr, c.output);
	struct copy_session_state sess4_st = {0};
	struct ext_image_copy_capture_session_v1 *sess4 =
		ext_image_copy_capture_manager_v1_create_session(c.copy_capture_mgr, ext_src3, 0);
	ext_image_copy_capture_session_v1_add_listener(sess4, &session_listener, &sess4_st);

	pump_roundtrip(server_display, c.display);
	assert(sc3.got_buffer && !sc3.got_failed);
	assert(sess4_st.got_done && !sess4_st.got_stopped);

	zwlr_screencopy_frame_v1_destroy(sc_frame3);
	ext_image_copy_capture_session_v1_destroy(sess4);
	ext_image_capture_source_v1_destroy(ext_src3);
	ext_output_image_capture_source_manager_v1_destroy(c.output_source_mgr);
	ext_image_copy_capture_manager_v1_destroy(c.copy_capture_mgr);
	zwlr_export_dmabuf_manager_v1_destroy(c.export_dmabuf_mgr);
	zwlr_screencopy_manager_v1_destroy(c.screencopy_mgr);
	wl_output_destroy(c.output);
	wl_registry_destroy(c.registry);
	pump_roundtrip(server_display, c.display);

	wl_display_disconnect(c.display);
	wl_event_loop_dispatch(loop, 0);

	wlr_output_destroy(output);
	wlr_allocator_destroy(allocator);
	wlr_renderer_destroy(renderer);
	wlr_backend_destroy(backend);
	wl_display_destroy(server_display);
}

static void build_did_edid(uint8_t edid[256], uint8_t did_version_byte) {
	memset(edid, 0, 256);
	// Minimal valid EDID 1.4 header with 1 extension block
	static const uint8_t hdr[8] = { 0x00, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0x00 };
	memcpy(edid, hdr, sizeof(hdr));
	edid[18] = 1;
	edid[19] = 4;
	edid[126] = 1; // 1 extension block
	uint8_t sum0 = 0;
	for (size_t i = 0; i < 127; i++) {
		sum0 = (uint8_t)(sum0 + edid[i]);
	}
	edid[127] = (uint8_t)(0u - sum0);

	uint8_t *b = edid + 128;
	b[0] = 0x70; // DisplayID extension tag
	b[1] = did_version_byte;
	// Payload: tag 0x81 (CTA Data Block), rev 0, dlen 9:
	//   - Extended tag 0x05 (Colorimetry): hdr=(7<<5)|3=0xE3, ext=0x05, byte2=0xC0 (BT2020), byte3=0
	//   - Extended tag 0x06 (HDR Static Metadata): hdr=(7<<5)|4=0xE4, ext=0x06, eotf=0x04 (PQ), sm=0x01, max_cll=0x50
	uint8_t payload[] = {
		0x81, 0x00, 9,
		0xE3, 0x05, 0xC0, 0x00,
		0xE4, 0x06, 0x04, 0x01, 0x50,
	};
	uint8_t section_len = (uint8_t)sizeof(payload);
	b[2] = section_len;
	b[3] = 0x00; // product type
	b[4] = 0x00; // extension count
	memcpy(b + 5, payload, section_len);

	uint8_t did_sum = 0;
	for (size_t i = 1; i < (size_t)section_len + 5; i++) {
		did_sum = (uint8_t)(did_sum + b[i]);
	}
	b[5 + section_len] = (uint8_t)(0u - did_sum);

	uint8_t ext_sum = 0;
	for (size_t i = 0; i < 127; i++) {
		ext_sum = (uint8_t)(ext_sum + b[i]);
	}
	b[127] = (uint8_t)(0u - ext_sum);
}

static void test_edid_did2_version(void) {
	uint8_t edid[256];
	struct wlr_kfx_output_hdr_caps caps = {0};

	// DisplayID 1.2 (version byte 0x12) must NOT be parsed as DisplayID 2.0 tag 0x81
	build_did_edid(edid, 0x12);
	assert(wlr_kfx_edid_parse_hdr_caps(edid, sizeof(edid), &caps));
	assert(!caps.supported);

	// DisplayID 2.0 (version byte 0x20) MUST be parsed
	build_did_edid(edid, 0x20);
	assert(wlr_kfx_edid_parse_hdr_caps(edid, sizeof(edid), &caps));
	assert(caps.supported);
	assert(caps.max_cll_nits > 0.0f);
}

static void test_scene_color_transforms(void) {
	struct wl_display *server_display = wl_display_create();
	assert(server_display != NULL);

	struct wl_event_loop *loop = wl_display_get_event_loop(server_display);
	struct wlr_backend *backend = wlr_headless_backend_create(loop);
	assert(backend != NULL);

	struct wlr_renderer *renderer = wlr_pixman_renderer_create();
	assert(renderer != NULL);

	struct wlr_allocator *allocator = wlr_allocator_autocreate(backend, renderer);
	assert(allocator != NULL);

	struct wlr_output *output = wlr_headless_add_output(backend, 64, 64);
	assert(output != NULL);
	assert(wlr_output_init_render(output, allocator, renderer));

	struct wlr_output_state state;
	wlr_output_state_init(&state);
	wlr_output_state_set_enabled(&state, true);
	assert(wlr_output_commit_state(output, &state));
	wlr_output_state_finish(&state);

	struct wlr_scene *scene = wlr_scene_create();
	assert(scene != NULL);
	struct wlr_scene_output *scene_output = wlr_scene_output_create(scene, output);
	assert(scene_output != NULL);

	// 1. Build HDR state without committing it (simulating KMS rejecting HDR)
	struct wlr_output_image_description hdr_desc = {
		.primaries = WLR_COLOR_NAMED_PRIMARIES_BT2020,
		.transfer_function = WLR_COLOR_TRANSFER_FUNCTION_ST2084_PQ,
	};
	wlr_output_state_init(&state);
	assert(wlr_output_state_set_image_description(&state, &hdr_desc));
	assert(wlr_scene_output_build_state(scene_output, &state, NULL));
	assert(scene_output->has_prev_image_description);
	assert(scene_output->prev_image_description.transfer_function ==
		WLR_COLOR_TRANSFER_FUNCTION_ST2084_PQ);
	wlr_output_state_finish(&state);

	// 2. Next frame reverts to SDR without WLR_OUTPUT_STATE_IMAGE_DESCRIPTION set;
	// scene_output must detect mismatch vs prev_image_description and rebuild back to SDR
	assert(output->image_description == NULL);
	wlr_output_state_init(&state);
	assert(wlr_scene_output_build_state(scene_output, &state, NULL));
	assert(!scene_output->has_prev_image_description);
	wlr_output_state_finish(&state);

	// 3. Non-matrix color_transform (LUT_3X1D) + HDR image_description must NOT abort
	uint16_t lut[4] = { 0, 21845, 43690, 65535 };
	struct wlr_color_transform *lut_tr = wlr_color_transform_init_lut_3x1d(4, lut, lut, lut);
	assert(lut_tr != NULL);
	wlr_output_state_init(&state);
	assert(wlr_output_state_set_image_description(&state, &hdr_desc));
	assert(wlr_scene_output_build_state(scene_output, &state,
		&(struct wlr_scene_output_state_options){
			.color_transform = lut_tr,
		}));
	assert(scene_output->combined_color_transform != NULL);
	wlr_output_state_finish(&state);
	wlr_color_transform_unref(lut_tr);

	wlr_scene_output_destroy(scene_output);
	wlr_scene_node_destroy(&scene->tree.node);
	wlr_output_destroy(output);
	wlr_allocator_destroy(allocator);
	wlr_renderer_destroy(renderer);
	wlr_backend_destroy(backend);
	wl_display_destroy(server_display);
}

int main(void) {
	test_capture_blocked();
	test_edid_did2_version();
	test_scene_color_transforms();
	return 0;
}
