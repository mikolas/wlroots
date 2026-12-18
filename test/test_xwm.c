#include <assert.h>
#include <stdint.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>
#include <wayland-server-core.h>
#include <wlr/types/wlr_compositor.h>
#include <wlr/util/log.h>
#include <wlr/xwayland/server.h>
#include <wlr/xwayland/shell.h>
#include <wlr/xwayland/xwayland.h>
#include "xwayland/xwm.h"

struct test_fixture {
	struct wl_display *display;
	struct wlr_compositor *compositor;
	struct wlr_xwayland_shell_v1 *shell_v1;
	struct wl_client *client;
	int client_fd;

	struct wlr_xwayland_server server;
	struct wlr_xwayland xwayland;
	struct wlr_xwm xwm;

	struct wl_listener new_surface_listener;
	struct wlr_surface *last_surface;
};

static void handle_test_new_surface(struct wl_listener *listener, void *data) {
	struct test_fixture *f = wl_container_of(listener, f, new_surface_listener);
	f->last_surface = data;
}

static void send_all(int fd, const void *buf, size_t len) {
	const uint8_t *p = buf;
	while (len > 0) {
		ssize_t n = write(fd, p, len);
		assert(n > 0);
		p += n;
		len -= (size_t)n;
	}
}

static void fixture_init(struct test_fixture *f) {
	*f = (struct test_fixture){0};

	f->display = wl_display_create();
	assert(f->display != NULL);

	f->compositor = wlr_compositor_create(f->display, 6, NULL);
	assert(f->compositor != NULL);

	f->shell_v1 = wlr_xwayland_shell_v1_create(f->display, 1);
	assert(f->shell_v1 != NULL);

	int sv[2];
	assert(socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, sv) == 0);
	f->client = wl_client_create(f->display, sv[0]);
	assert(f->client != NULL);
	f->client_fd = sv[1];

	f->new_surface_listener.notify = handle_test_new_surface;
	wl_signal_add(&f->compositor->events.new_surface, &f->new_surface_listener);

	// Bind wl_compositor (global name 1) as object id 3 via wl_display.get_registry (id 2)
	const uint32_t get_registry[] = {
		1, (12u << 16) | 1u, 2,
	};
	send_all(f->client_fd, get_registry, sizeof(get_registry));

	const char iface[] = "wl_compositor";
	uint32_t bind_msg[10] = {0};
	bind_msg[0] = 2; // wl_registry
	bind_msg[1] = (40u << 16) | 0u; // opcode 0: bind
	bind_msg[2] = 1; // global name 1 (wl_compositor)
	bind_msg[3] = sizeof(iface); // string length including NUL (14)
	memcpy(&bind_msg[4], iface, sizeof(iface));
	bind_msg[8] = 4; // version
	bind_msg[9] = 3; // new_id for wl_compositor
	send_all(f->client_fd, bind_msg, sizeof(bind_msg));

	struct wl_event_loop *loop = wl_display_get_event_loop(f->display);
	wl_event_loop_dispatch(loop, 0);

	f->server.client = f->client;
	f->xwayland.server = &f->server;
	f->xwayland.shell_v1 = f->shell_v1;
	f->xwayland.compositor = f->compositor;

	f->xwm.xwayland = &f->xwayland;
	f->xwm.xcb_conn = xcb_connect_to_fd(-1, NULL);
	assert(f->xwm.xcb_conn != NULL);
	wl_list_init(&f->xwm.surfaces);
	wl_list_init(&f->xwm.surfaces_in_stack_order);
	wl_list_init(&f->xwm.unpaired_surfaces);
	wl_list_init(&f->xwm.pending_startup_ids);
}

static struct wlr_surface *fixture_create_surface(struct test_fixture *f, uint32_t id) {
	f->last_surface = NULL;
	const uint32_t create_surface[] = {
		3, (12u << 16) | 0u, id,
	};
	send_all(f->client_fd, create_surface, sizeof(create_surface));

	struct wl_event_loop *loop = wl_display_get_event_loop(f->display);
	wl_event_loop_dispatch(loop, 0);

	assert(f->last_surface != NULL);
	assert(wl_resource_get_id(f->last_surface->resource) == id);
	return f->last_surface;
}

static void init_xsurface(struct wlr_xwm *xwm, struct wlr_xwayland_surface *xsurface,
		xcb_window_t window_id) {
	*xsurface = (struct wlr_xwayland_surface){
		.window_id = window_id,
		.xwm = xwm,
	};
	wl_list_init(&xsurface->link);
	wl_list_init(&xsurface->stack_link);
	wl_list_init(&xsurface->unpaired_link);
	wl_list_init(&xsurface->children);
	wl_list_init(&xsurface->parent_link);
	wl_signal_init(&xsurface->events.associate);
	wl_signal_init(&xsurface->events.dissociate);
	wl_signal_init(&xsurface->events.destroy);
	wl_list_insert(&xwm->surfaces, &xsurface->link);
}

static void cleanup_xsurface(struct wlr_xwayland_surface *xsurface) {
	if (xsurface->surface != NULL) {
		wl_list_remove(&xsurface->surface_commit.link);
		wl_list_remove(&xsurface->surface_map.link);
		wl_list_remove(&xsurface->surface_unmap.link);
		wlr_addon_finish(&xsurface->surface_addon);
		xsurface->surface = NULL;
	}
	wl_list_remove(&xsurface->unpaired_link);
	wl_list_remove(&xsurface->link);
}

static void fixture_finish(struct test_fixture *f) {
	wl_list_remove(&f->new_surface_listener.link);
	xcb_disconnect(f->xwm.xcb_conn);
	wl_display_destroy_clients(f->display);
	close(f->client_fd);
	wl_display_destroy(f->display);
}

static void test_duplicate_surface_serial_message(void) {
	struct test_fixture f;
	fixture_init(&f);

	struct wlr_surface *surface1 = fixture_create_surface(&f, 4);
	struct wlr_surface *surface2 = fixture_create_surface(&f, 5);

	struct wlr_xwayland_surface_v1 shell_surf1 = {
		.surface = surface1,
		.serial = 1,
		.shell = f.shell_v1,
	};
	wl_list_insert(&f.shell_v1->surfaces, &shell_surf1.link);

	struct wlr_xwayland_surface_v1 shell_surf2 = {
		.surface = surface2,
		.serial = 2,
		.shell = f.shell_v1,
	};
	wl_list_insert(&f.shell_v1->surfaces, &shell_surf2.link);

	struct wlr_xwayland_surface w1, w2;
	init_xsurface(&f.xwm, &w1, 100);
	init_xsurface(&f.xwm, &w2, 200);

	// Associate w1 with surface1 via WL_SURFACE_SERIAL
	xcb_client_message_event_t ev1 = {
		.window = w1.window_id,
		.data.data32 = { 1, 0 },
	};
	xwm_handle_surface_serial_message(&f.xwm, &ev1);
	assert(w1.surface == surface1);
	assert(w1.serial == 1);
	assert(wlr_xwayland_surface_try_from_wlr_surface(surface1) == &w1);

	// Send duplicate WL_SURFACE_SERIAL for w2 referencing surface1:
	// must not SIGABRT in wlr_addon_init and must not persist spoofed serial on w2
	xcb_client_message_event_t ev2 = {
		.window = w2.window_id,
		.data.data32 = { 1, 0 },
	};
	xwm_handle_surface_serial_message(&f.xwm, &ev2);
	assert(w2.surface == NULL);
	assert(w2.serial == 0);
	assert(wl_list_empty(&w2.unpaired_link));
	assert(w1.surface == surface1);

	// w2 must still be able to associate with its real surface2 later
	xcb_client_message_event_t ev3 = {
		.window = w2.window_id,
		.data.data32 = { 2, 0 },
	};
	xwm_handle_surface_serial_message(&f.xwm, &ev3);
	assert(w2.surface == surface2);
	assert(w2.serial == 2);

	cleanup_xsurface(&w1);
	cleanup_xsurface(&w2);
	wl_list_remove(&shell_surf1.link);
	wl_list_remove(&shell_surf2.link);
	fixture_finish(&f);
}

static void test_zero_surface_serial_rejected(void) {
	struct test_fixture f;
	fixture_init(&f);

	struct wlr_surface *surface1 = fixture_create_surface(&f, 4);

	// Uninitialized shell surface with serial == 0
	struct wlr_xwayland_surface_v1 shell_surf = {
		.surface = surface1,
		.serial = 0,
		.shell = f.shell_v1,
	};
	wl_list_insert(&f.shell_v1->surfaces, &shell_surf.link);

	struct wlr_xwayland_surface w1;
	init_xsurface(&f.xwm, &w1, 100);

	xcb_client_message_event_t ev = {
		.window = w1.window_id,
		.data.data32 = { 0, 0 },
	};
	xwm_handle_surface_serial_message(&f.xwm, &ev);
	assert(w1.surface == NULL);
	assert(w1.serial == 0);
	assert(wl_list_empty(&w1.unpaired_link));

	cleanup_xsurface(&w1);
	wl_list_remove(&shell_surf.link);
	fixture_finish(&f);
}

static void test_duplicate_surface_id_message(void) {
	struct test_fixture f;
	fixture_init(&f);

	struct wlr_surface *surface1 = fixture_create_surface(&f, 4);
	struct wlr_surface *surface2 = fixture_create_surface(&f, 5);

	struct wlr_xwayland_surface w1, w2;
	init_xsurface(&f.xwm, &w1, 100);
	init_xsurface(&f.xwm, &w2, 200);

	// Associate w1 with surface1 via WL_SURFACE_ID
	xcb_client_message_event_t ev1 = {
		.window = w1.window_id,
		.data.data32 = { 4 },
	};
	xwm_handle_surface_id_message(&f.xwm, &ev1);
	assert(w1.surface == surface1);

	// Duplicate WL_SURFACE_ID for w2 referencing surface1 must be rejected safely
	xcb_client_message_event_t ev2 = {
		.window = w2.window_id,
		.data.data32 = { 4 },
	};
	xwm_handle_surface_id_message(&f.xwm, &ev2);
	assert(w2.surface == NULL);
	assert(w2.surface_id == 0);
	assert(wl_list_empty(&w2.unpaired_link));
	assert(w1.surface == surface1);

	// w2 can still pair with surface2
	xcb_client_message_event_t ev3 = {
		.window = w2.window_id,
		.data.data32 = { 5 },
	};
	xwm_handle_surface_id_message(&f.xwm, &ev3);
	assert(w2.surface == surface2);

	cleanup_xsurface(&w1);
	cleanup_xsurface(&w2);
	fixture_finish(&f);
}

static void test_mixed_id_and_serial_messages(void) {
	struct test_fixture f;
	fixture_init(&f);

	struct wlr_surface *surface1 = fixture_create_surface(&f, 4);
	struct wlr_surface *surface2 = fixture_create_surface(&f, 5);

	struct wlr_xwayland_surface_v1 shell_surf2 = {
		.surface = surface2,
		.serial = 42,
		.shell = f.shell_v1,
	};
	wl_list_insert(&f.shell_v1->surfaces, &shell_surf2.link);

	struct wlr_xwayland_surface w1;
	init_xsurface(&f.xwm, &w1, 100);

	// First pair w1 via WL_SURFACE_ID (w1.surface != NULL, w1.serial == 0)
	xcb_client_message_event_t ev_id = {
		.window = w1.window_id,
		.data.data32 = { 4 },
	};
	xwm_handle_surface_id_message(&f.xwm, &ev_id);
	assert(w1.surface == surface1);
	assert(w1.serial == 0);

	// Now send WL_SURFACE_SERIAL for w1: must not hit assert(xsurface->surface == NULL)
	xcb_client_message_event_t ev_serial = {
		.window = w1.window_id,
		.data.data32 = { 42, 0 },
	};
	xwm_handle_surface_serial_message(&f.xwm, &ev_serial);
	assert(w1.surface == surface1);
	assert(w1.serial == 0);

	cleanup_xsurface(&w1);
	wl_list_remove(&shell_surf2.link);
	fixture_finish(&f);
}

static void test_new_surface_handlers_reject_already_associated(void) {
	struct test_fixture f;
	fixture_init(&f);

	struct wlr_surface *surface1 = fixture_create_surface(&f, 4);

	struct wlr_xwayland_surface w1, w2, w3;
	init_xsurface(&f.xwm, &w1, 100);
	init_xsurface(&f.xwm, &w2, 200);
	init_xsurface(&f.xwm, &w3, 300);

	// Associate w1 with surface1
	xcb_client_message_event_t ev1 = {
		.window = w1.window_id,
		.data.data32 = { 4 },
	};
	xwm_handle_surface_id_message(&f.xwm, &ev1);
	assert(w1.surface == surface1);

	// Queue w2 as unpaired with matching serial 99
	w2.serial = 99;
	wl_list_remove(&w2.unpaired_link);
	wl_list_insert(&f.xwm.unpaired_surfaces, &w2.unpaired_link);

	// Queue w3 as unpaired with matching surface_id 4
	w3.surface_id = 4;
	wl_list_remove(&w3.unpaired_link);
	wl_list_insert(&f.xwm.unpaired_surfaces, &w3.unpaired_link);

	// handle_shell_v1_new_surface with already-associated surface1 must reject
	struct wlr_xwayland_surface_v1 shell_surf = {
		.surface = surface1,
		.serial = 99,
		.shell = f.shell_v1,
	};
	xwm_handle_shell_v1_new_surface(&f.xwm.shell_v1_new_surface, &shell_surf);
	assert(w2.surface == NULL);
	assert(w1.surface == surface1);

	// handle_compositor_new_surface with already-associated surface1 must reject
	xwm_handle_compositor_new_surface(&f.xwm.compositor_new_surface, surface1);
	assert(w3.surface == NULL);
	assert(w1.surface == surface1);

	cleanup_xsurface(&w1);
	cleanup_xsurface(&w2);
	cleanup_xsurface(&w3);
	fixture_finish(&f);
}

int main(void) {
	wlr_log_init(WLR_DEBUG, NULL);

	test_duplicate_surface_serial_message();
	test_zero_surface_serial_rejected();
	test_duplicate_surface_id_message();
	test_mixed_id_and_serial_messages();
	test_new_surface_handlers_reject_already_associated();

	return 0;
}
