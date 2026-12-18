#include <assert.h>
#include <errno.h>
#include <poll.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>
#include <wayland-client.h>
#include <wayland-server-core.h>
#include <wlr/types/wlr_compositor.h>
#include <wlr/types/wlr_seat.h>
#include <wlr/types/wlr_xdg_shell.h>
#include "xdg-shell-client-protocol.h"

#if defined(__SANITIZE_ADDRESS__)
const char *__asan_default_options(void);
const char *__asan_default_options(void) {
	// libwayland-server and libwayland-client both define wl_*_interface symbols
	return "detect_odr_violation=0";
}
#endif

struct test_client {
	struct wl_display *display;
	struct wl_registry *registry;
	struct wl_compositor *compositor;
	struct xdg_wm_base *wm_base;
	struct wl_seat *seats[2];
	size_t num_seats;
};

static void registry_handle_global(void *data, struct wl_registry *registry,
		uint32_t name, const char *interface, uint32_t version) {
	struct test_client *client = data;
	if (strcmp(interface, wl_compositor_interface.name) == 0) {
		client->compositor = wl_registry_bind(registry, name,
			&wl_compositor_interface, 4);
	} else if (strcmp(interface, xdg_wm_base_interface.name) == 0) {
		client->wm_base = wl_registry_bind(registry, name,
			&xdg_wm_base_interface, 2);
	} else if (strcmp(interface, wl_seat_interface.name) == 0 &&
			client->num_seats < 2) {
		client->seats[client->num_seats++] = wl_registry_bind(registry, name,
			&wl_seat_interface, 1);
	}
}

static void registry_handle_global_remove(void *data,
		struct wl_registry *registry, uint32_t name) {
	// no-op
}

static const struct wl_registry_listener registry_listener = {
	.global = registry_handle_global,
	.global_remove = registry_handle_global_remove,
};

static void pump_events(struct wl_display *server_display,
		struct wl_display *client_display) {
	struct wl_event_loop *loop = wl_display_get_event_loop(server_display);
	for (int i = 0; i < 8; i++) {
		wl_display_flush(client_display);
		wl_event_loop_dispatch(loop, 0);
		wl_display_flush_clients(server_display);

		if (wl_display_prepare_read(client_display) == 0) {
			struct pollfd pfd = {
				.fd = wl_display_get_fd(client_display),
				.events = POLLIN,
			};
			if (poll(&pfd, 1, 0) > 0) {
				wl_display_read_events(client_display);
			} else {
				wl_display_cancel_read(client_display);
			}
		}
		wl_display_dispatch_pending(client_display);
	}
}

static struct xdg_positioner *create_valid_positioner(
		struct xdg_wm_base *wm_base) {
	struct xdg_positioner *pos = xdg_wm_base_create_positioner(wm_base);
	assert(pos != NULL);
	xdg_positioner_set_size(pos, 100, 100);
	xdg_positioner_set_anchor_rect(pos, 0, 0, 10, 10);
	return pos;
}

static void test_client_finish(struct test_client *client) {
	for (size_t i = 0; i < client->num_seats; i++) {
		wl_seat_destroy(client->seats[i]);
	}
	if (client->wm_base != NULL) {
		xdg_wm_base_destroy(client->wm_base);
	}
	if (client->compositor != NULL) {
		wl_compositor_destroy(client->compositor);
	}
	if (client->registry != NULL) {
		wl_registry_destroy(client->registry);
	}
	if (client->display != NULL) {
		wl_display_disconnect(client->display);
	}
}

static void test_duplicate_popup_grab_same_seat(void) {
	struct wl_display *server_display = wl_display_create();
	assert(server_display != NULL);

	struct wlr_compositor *compositor =
		wlr_compositor_create(server_display, 6, NULL);
	assert(compositor != NULL);

	struct wlr_seat *seat = wlr_seat_create(server_display, "seat0");
	assert(seat != NULL);

	struct wlr_xdg_shell *xdg_shell = wlr_xdg_shell_create(server_display, 6);
	assert(xdg_shell != NULL);

	int fds[2];
	assert(socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, fds) == 0);

	struct wl_client *server_client = wl_client_create(server_display, fds[0]);
	assert(server_client != NULL);

	struct test_client client = { 0 };
	client.display = wl_display_connect_to_fd(fds[1]);
	assert(client.display != NULL);

	client.registry = wl_display_get_registry(client.display);
	wl_registry_add_listener(client.registry, &registry_listener, &client);
	pump_events(server_display, client.display);

	assert(client.compositor != NULL);
	assert(client.wm_base != NULL);
	assert(client.num_seats == 1);

	struct wl_surface *parent_wl = wl_compositor_create_surface(client.compositor);
	struct xdg_surface *parent_xdg =
		xdg_wm_base_get_xdg_surface(client.wm_base, parent_wl);
	struct xdg_toplevel *parent_toplevel = xdg_surface_get_toplevel(parent_xdg);

	struct wl_surface *popup_wl = wl_compositor_create_surface(client.compositor);
	struct xdg_surface *popup_xdg =
		xdg_wm_base_get_xdg_surface(client.wm_base, popup_wl);
	struct xdg_positioner *pos = create_valid_positioner(client.wm_base);
	struct xdg_popup *popup = xdg_surface_get_popup(popup_xdg, parent_xdg, pos);
	xdg_positioner_destroy(pos);

	pump_events(server_display, client.display);
	assert(wl_display_get_error(client.display) == 0);

	// Send xdg_popup.grab twice on the same unmapped popup
	xdg_popup_grab(popup, client.seats[0], 0);
	xdg_popup_grab(popup, client.seats[0], 0);
	pump_events(server_display, client.display);

	assert(wl_display_get_error(client.display) == EPROTO);
	const struct wl_interface *iface = NULL;
	uint32_t err = wl_display_get_protocol_error(client.display, &iface, NULL);
	assert(iface == &xdg_popup_interface);
	assert(err == XDG_POPUP_ERROR_INVALID_GRAB);

	xdg_popup_destroy(popup);
	pump_events(server_display, client.display);

	// Ending the pointer grab must not hit a heap-use-after-free
	if (seat->pointer_state.grab != NULL) {
		wlr_seat_pointer_end_grab(seat);
	}

	assert(!wlr_seat_pointer_has_grab(seat));
	assert(wl_list_empty(&xdg_shell->popup_grabs));

	xdg_surface_destroy(popup_xdg);
	wl_surface_destroy(popup_wl);
	xdg_toplevel_destroy(parent_toplevel);
	xdg_surface_destroy(parent_xdg);
	wl_surface_destroy(parent_wl);
	test_client_finish(&client);

	wl_display_destroy_clients(server_display);
	wl_display_destroy(server_display);
}

static void test_duplicate_popup_grab_different_seat(void) {
	struct wl_display *server_display = wl_display_create();
	assert(server_display != NULL);

	struct wlr_compositor *compositor =
		wlr_compositor_create(server_display, 6, NULL);
	assert(compositor != NULL);

	struct wlr_seat *seat1 = wlr_seat_create(server_display, "seat0");
	assert(seat1 != NULL);
	struct wlr_seat *seat2 = wlr_seat_create(server_display, "seat1");
	assert(seat2 != NULL);

	struct wlr_xdg_shell *xdg_shell = wlr_xdg_shell_create(server_display, 6);
	assert(xdg_shell != NULL);

	int fds[2];
	assert(socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, fds) == 0);

	struct wl_client *server_client = wl_client_create(server_display, fds[0]);
	assert(server_client != NULL);

	struct test_client client = { 0 };
	client.display = wl_display_connect_to_fd(fds[1]);
	assert(client.display != NULL);

	client.registry = wl_display_get_registry(client.display);
	wl_registry_add_listener(client.registry, &registry_listener, &client);
	pump_events(server_display, client.display);

	assert(client.compositor != NULL);
	assert(client.wm_base != NULL);
	assert(client.num_seats == 2);

	struct wl_surface *parent_wl = wl_compositor_create_surface(client.compositor);
	struct xdg_surface *parent_xdg =
		xdg_wm_base_get_xdg_surface(client.wm_base, parent_wl);
	struct xdg_toplevel *parent_toplevel = xdg_surface_get_toplevel(parent_xdg);

	struct wl_surface *popup_wl = wl_compositor_create_surface(client.compositor);
	struct xdg_surface *popup_xdg =
		xdg_wm_base_get_xdg_surface(client.wm_base, popup_wl);
	struct xdg_positioner *pos = create_valid_positioner(client.wm_base);
	struct xdg_popup *popup = xdg_surface_get_popup(popup_xdg, parent_xdg, pos);
	xdg_positioner_destroy(pos);

	pump_events(server_display, client.display);
	assert(wl_display_get_error(client.display) == 0);

	// Grab on seat1, then attempt to grab the same popup on seat2
	xdg_popup_grab(popup, client.seats[0], 0);
	xdg_popup_grab(popup, client.seats[1], 0);
	pump_events(server_display, client.display);

	assert(wl_display_get_error(client.display) == EPROTO);
	const struct wl_interface *iface = NULL;
	uint32_t err = wl_display_get_protocol_error(client.display, &iface, NULL);
	assert(iface == &xdg_popup_interface);
	assert(err == XDG_POPUP_ERROR_INVALID_GRAB);

	xdg_popup_destroy(popup);
	pump_events(server_display, client.display);

	if (seat1->pointer_state.grab != NULL) {
		wlr_seat_pointer_end_grab(seat1);
	}
	if (seat2->pointer_state.grab != NULL) {
		wlr_seat_pointer_end_grab(seat2);
	}

	assert(!wlr_seat_pointer_has_grab(seat1));
	assert(!wlr_seat_pointer_has_grab(seat2));
	assert(wl_list_empty(&xdg_shell->popup_grabs));

	xdg_surface_destroy(popup_xdg);
	wl_surface_destroy(popup_wl);
	xdg_toplevel_destroy(parent_toplevel);
	xdg_surface_destroy(parent_xdg);
	wl_surface_destroy(parent_wl);
	test_client_finish(&client);

	wl_display_destroy_clients(server_display);
	wl_display_destroy(server_display);
}

static void test_nested_popup_grab(void) {
	struct wl_display *server_display = wl_display_create();
	assert(server_display != NULL);

	struct wlr_compositor *compositor =
		wlr_compositor_create(server_display, 6, NULL);
	assert(compositor != NULL);

	struct wlr_seat *seat = wlr_seat_create(server_display, "seat0");
	assert(seat != NULL);

	struct wlr_xdg_shell *xdg_shell = wlr_xdg_shell_create(server_display, 6);
	assert(xdg_shell != NULL);

	int fds[2];
	assert(socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, fds) == 0);

	struct wl_client *server_client = wl_client_create(server_display, fds[0]);
	assert(server_client != NULL);

	struct test_client client = { 0 };
	client.display = wl_display_connect_to_fd(fds[1]);
	assert(client.display != NULL);

	client.registry = wl_display_get_registry(client.display);
	wl_registry_add_listener(client.registry, &registry_listener, &client);
	pump_events(server_display, client.display);

	assert(client.compositor != NULL);
	assert(client.wm_base != NULL);
	assert(client.num_seats == 1);

	struct wl_surface *parent_wl = wl_compositor_create_surface(client.compositor);
	struct xdg_surface *parent_xdg =
		xdg_wm_base_get_xdg_surface(client.wm_base, parent_wl);
	struct xdg_toplevel *parent_toplevel = xdg_surface_get_toplevel(parent_xdg);

	struct wl_surface *popup1_wl = wl_compositor_create_surface(client.compositor);
	struct xdg_surface *popup1_xdg =
		xdg_wm_base_get_xdg_surface(client.wm_base, popup1_wl);
	struct xdg_positioner *pos1 = create_valid_positioner(client.wm_base);
	struct xdg_popup *popup1 = xdg_surface_get_popup(popup1_xdg, parent_xdg, pos1);
	xdg_positioner_destroy(pos1);
	xdg_popup_grab(popup1, client.seats[0], 0);

	struct wl_surface *popup2_wl = wl_compositor_create_surface(client.compositor);
	struct xdg_surface *popup2_xdg =
		xdg_wm_base_get_xdg_surface(client.wm_base, popup2_wl);
	struct xdg_positioner *pos2 = create_valid_positioner(client.wm_base);
	struct xdg_popup *popup2 = xdg_surface_get_popup(popup2_xdg, popup1_xdg, pos2);
	xdg_positioner_destroy(pos2);
	xdg_popup_grab(popup2, client.seats[0], 0);

	pump_events(server_display, client.display);
	assert(wl_display_get_error(client.display) == 0);
	assert(wlr_seat_pointer_has_grab(seat));
	assert(!wl_list_empty(&xdg_shell->popup_grabs));

	xdg_popup_destroy(popup2);
	xdg_popup_destroy(popup1);
	pump_events(server_display, client.display);

	assert(wl_display_get_error(client.display) == 0);
	assert(!wlr_seat_pointer_has_grab(seat));
	assert(wl_list_empty(&xdg_shell->popup_grabs));

	xdg_surface_destroy(popup2_xdg);
	wl_surface_destroy(popup2_wl);
	xdg_surface_destroy(popup1_xdg);
	wl_surface_destroy(popup1_wl);
	xdg_toplevel_destroy(parent_toplevel);
	xdg_surface_destroy(parent_xdg);
	wl_surface_destroy(parent_wl);
	test_client_finish(&client);

	wl_display_destroy_clients(server_display);
	wl_display_destroy(server_display);
}

int main(void) {
#ifdef NDEBUG
	fprintf(stderr, "NDEBUG must be disabled for tests\n");
	return 1;
#endif

	test_duplicate_popup_grab_same_seat();
	test_duplicate_popup_grab_different_seat();
	test_nested_popup_grab();
	return 0;
}
