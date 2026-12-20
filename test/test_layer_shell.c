#include <assert.h>
#include <poll.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>
#include <wayland-client-core.h>
#include <wayland-client-protocol.h>
#include <wayland-server-core.h>
#include <wlr/types/wlr_compositor.h>
#include <wlr/types/wlr_layer_shell_v1.h>
#include <wlr/types/wlr_xdg_shell.h>

#include "wlr-layer-shell-unstable-v1-client-protocol.h"
#include "xdg-shell-client-protocol.h"

struct test_client {
	struct wl_display *display;
	struct wl_registry *registry;
	struct wl_compositor *compositor;
	struct xdg_wm_base *xdg_wm_base;
	struct zwlr_layer_shell_v1 *layer_shell;
};

struct test_server {
	struct wl_display *display;
	struct wlr_compositor *compositor;
	struct wlr_xdg_shell *xdg_shell;
	struct wlr_layer_shell_v1 *layer_shell;

	struct wl_listener new_layer_surface;
	struct wl_listener new_xdg_popup;

	struct wlr_layer_surface_v1 *layer_surface;
	struct wl_listener layer_surface_destroy;
	struct wl_listener layer_surface_new_popup;
	int layer_new_popup_count;

	struct wlr_xdg_popup *xdg_popup;
	struct wl_listener xdg_popup_destroy;
};

static void registry_handle_global(void *data, struct wl_registry *registry,
		uint32_t name, const char *interface, uint32_t version) {
	struct test_client *client = data;
	if (strcmp(interface, wl_compositor_interface.name) == 0) {
		client->compositor = wl_registry_bind(registry, name,
			&wl_compositor_interface, version < 6 ? version : 6);
	} else if (strcmp(interface, xdg_wm_base_interface.name) == 0) {
		client->xdg_wm_base = wl_registry_bind(registry, name,
			&xdg_wm_base_interface, version < 6 ? version : 6);
	} else if (strcmp(interface, zwlr_layer_shell_v1_interface.name) == 0) {
		client->layer_shell = wl_registry_bind(registry, name,
			&zwlr_layer_shell_v1_interface, version < 5 ? version : 5);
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

static void handle_layer_surface_destroy(struct wl_listener *listener, void *data) {
	struct test_server *server =
		wl_container_of(listener, server, layer_surface_destroy);
	wl_list_remove(&server->layer_surface_destroy.link);
	wl_list_remove(&server->layer_surface_new_popup.link);
	server->layer_surface = NULL;
}

static void handle_layer_surface_new_popup(struct wl_listener *listener, void *data) {
	struct test_server *server =
		wl_container_of(listener, server, layer_surface_new_popup);
	server->layer_new_popup_count++;
}

static void handle_new_layer_surface(struct wl_listener *listener, void *data) {
	struct test_server *server =
		wl_container_of(listener, server, new_layer_surface);
	struct wlr_layer_surface_v1 *layer_surface = data;
	assert(server->layer_surface == NULL);
	server->layer_surface = layer_surface;

	server->layer_surface_destroy.notify = handle_layer_surface_destroy;
	wl_signal_add(&layer_surface->events.destroy, &server->layer_surface_destroy);

	server->layer_surface_new_popup.notify = handle_layer_surface_new_popup;
	wl_signal_add(&layer_surface->events.new_popup, &server->layer_surface_new_popup);
}

static void handle_xdg_popup_destroy(struct wl_listener *listener, void *data) {
	struct test_server *server =
		wl_container_of(listener, server, xdg_popup_destroy);
	wl_list_remove(&server->xdg_popup_destroy.link);
	server->xdg_popup = NULL;
}

static void handle_new_xdg_popup(struct wl_listener *listener, void *data) {
	struct test_server *server =
		wl_container_of(listener, server, new_xdg_popup);
	struct wlr_xdg_popup *popup = data;
	assert(server->xdg_popup == NULL);
	server->xdg_popup = popup;

	server->xdg_popup_destroy.notify = handle_xdg_popup_destroy;
	wl_signal_add(&popup->events.destroy, &server->xdg_popup_destroy);
}

static void pump(struct test_server *server, struct test_client *client) {
	for (int i = 0; i < 4; i++) {
		wl_display_flush(client->display);
		wl_event_loop_dispatch(wl_display_get_event_loop(server->display), 0);
		wl_display_flush_clients(server->display);

		while (wl_display_prepare_read(client->display) != 0) {
			wl_display_dispatch_pending(client->display);
		}
		struct pollfd pfd = {
			.fd = wl_display_get_fd(client->display),
			.events = POLLIN,
		};
		if (poll(&pfd, 1, 0) > 0) {
			wl_display_read_events(client->display);
			wl_display_dispatch_pending(client->display);
		} else {
			wl_display_cancel_read(client->display);
		}
	}
}

static void setup_fixture(struct test_server *server, struct test_client *client) {
	memset(server, 0, sizeof(*server));
	memset(client, 0, sizeof(*client));

	server->display = wl_display_create();
	assert(server->display != NULL);

	server->compositor = wlr_compositor_create(server->display, 6, NULL);
	assert(server->compositor != NULL);

	server->xdg_shell = wlr_xdg_shell_create(server->display, 6);
	assert(server->xdg_shell != NULL);

	server->layer_shell = wlr_layer_shell_v1_create(server->display, 5);
	assert(server->layer_shell != NULL);

	server->new_layer_surface.notify = handle_new_layer_surface;
	wl_signal_add(&server->layer_shell->events.new_surface,
		&server->new_layer_surface);

	server->new_xdg_popup.notify = handle_new_xdg_popup;
	wl_signal_add(&server->xdg_shell->events.new_popup, &server->new_xdg_popup);

	int fds[2];
	assert(socketpair(AF_UNIX, SOCK_STREAM, 0, fds) == 0);

	struct wl_client *server_client = wl_client_create(server->display, fds[0]);
	assert(server_client != NULL);

	client->display = wl_display_connect_to_fd(fds[1]);
	assert(client->display != NULL);

	client->registry = wl_display_get_registry(client->display);
	assert(client->registry != NULL);
	wl_registry_add_listener(client->registry, &registry_listener, client);

	pump(server, client);
	assert(client->compositor != NULL);
	assert(client->xdg_wm_base != NULL);
	assert(client->layer_shell != NULL);
}

static void teardown_fixture(struct test_server *server, struct test_client *client) {
	if (client->layer_shell != NULL) {
		zwlr_layer_shell_v1_destroy(client->layer_shell);
	}
	if (client->xdg_wm_base != NULL) {
		xdg_wm_base_destroy(client->xdg_wm_base);
	}
	if (client->compositor != NULL) {
		wl_compositor_destroy(client->compositor);
	}
	if (client->registry != NULL) {
		wl_registry_destroy(client->registry);
	}
	wl_display_disconnect(client->display);

	wl_display_destroy_clients(server->display);
	wl_list_remove(&server->new_layer_surface.link);
	wl_list_remove(&server->new_xdg_popup.link);
	wl_display_destroy(server->display);
}

static struct xdg_popup *create_client_popup(struct test_client *client,
		struct wl_surface **out_wl_surface,
		struct xdg_surface **out_xdg_surface) {
	struct wl_surface *wl_surface = wl_compositor_create_surface(client->compositor);
	assert(wl_surface != NULL);

	struct xdg_surface *xdg_surface =
		xdg_wm_base_get_xdg_surface(client->xdg_wm_base, wl_surface);
	assert(xdg_surface != NULL);

	struct xdg_positioner *positioner =
		xdg_wm_base_create_positioner(client->xdg_wm_base);
	assert(positioner != NULL);
	xdg_positioner_set_size(positioner, 100, 100);
	xdg_positioner_set_anchor_rect(positioner, 0, 0, 10, 10);

	struct xdg_popup *popup =
		xdg_surface_get_popup(xdg_surface, NULL, positioner);
	assert(popup != NULL);
	xdg_positioner_destroy(positioner);

	*out_wl_surface = wl_surface;
	*out_xdg_surface = xdg_surface;
	return popup;
}

static void test_get_popup_inert_popup(void) {
	struct test_server server;
	struct test_client client;
	setup_fixture(&server, &client);

	struct wl_surface *layer_wl_surface =
		wl_compositor_create_surface(client.compositor);
	struct zwlr_layer_surface_v1 *layer_surface =
		zwlr_layer_shell_v1_get_layer_surface(client.layer_shell,
			layer_wl_surface, NULL, ZWLR_LAYER_SHELL_V1_LAYER_TOP, "test");

	struct wl_surface *popup_wl_surface = NULL;
	struct xdg_surface *popup_xdg_surface = NULL;
	struct xdg_popup *popup =
		create_client_popup(&client, &popup_wl_surface, &popup_xdg_surface);

	pump(&server, &client);
	assert(server.layer_surface != NULL);
	assert(server.xdg_popup != NULL);

	// Render the xdg_popup resource inert server-side while keeping it alive
	wlr_xdg_popup_destroy(server.xdg_popup);
	assert(server.xdg_popup == NULL);

	// Passing an inert xdg_popup to zwlr_layer_surface_v1.get_popup must be ignored
	zwlr_layer_surface_v1_get_popup(layer_surface, popup);
	pump(&server, &client);

	assert(wl_display_get_error(client.display) == 0);
	assert(server.layer_new_popup_count == 0);
	assert(wl_list_empty(&server.layer_surface->popups));

	xdg_popup_destroy(popup);
	xdg_surface_destroy(popup_xdg_surface);
	wl_surface_destroy(popup_wl_surface);
	zwlr_layer_surface_v1_destroy(layer_surface);
	wl_surface_destroy(layer_wl_surface);

	teardown_fixture(&server, &client);
}

static void test_get_popup_inert_parent(void) {
	struct test_server server;
	struct test_client client;
	setup_fixture(&server, &client);

	struct wl_surface *layer_wl_surface =
		wl_compositor_create_surface(client.compositor);
	struct zwlr_layer_surface_v1 *layer_surface =
		zwlr_layer_shell_v1_get_layer_surface(client.layer_shell,
			layer_wl_surface, NULL, ZWLR_LAYER_SHELL_V1_LAYER_TOP, "test");

	struct wl_surface *popup_wl_surface = NULL;
	struct xdg_surface *popup_xdg_surface = NULL;
	struct xdg_popup *popup =
		create_client_popup(&client, &popup_wl_surface, &popup_xdg_surface);

	pump(&server, &client);
	assert(server.layer_surface != NULL);
	assert(server.xdg_popup != NULL);

	// Render the layer surface resource inert server-side
	wlr_layer_surface_v1_destroy(server.layer_surface);
	assert(server.layer_surface == NULL);

	zwlr_layer_surface_v1_get_popup(layer_surface, popup);
	pump(&server, &client);

	assert(wl_display_get_error(client.display) == 0);
	assert(server.layer_new_popup_count == 0);
	assert(server.xdg_popup != NULL);
	assert(server.xdg_popup->parent == NULL);

	xdg_popup_destroy(popup);
	xdg_surface_destroy(popup_xdg_surface);
	wl_surface_destroy(popup_wl_surface);
	zwlr_layer_surface_v1_destroy(layer_surface);
	wl_surface_destroy(layer_wl_surface);

	teardown_fixture(&server, &client);
}

static void test_get_popup_both_inert(void) {
	struct test_server server;
	struct test_client client;
	setup_fixture(&server, &client);

	struct wl_surface *layer_wl_surface =
		wl_compositor_create_surface(client.compositor);
	struct zwlr_layer_surface_v1 *layer_surface =
		zwlr_layer_shell_v1_get_layer_surface(client.layer_shell,
			layer_wl_surface, NULL, ZWLR_LAYER_SHELL_V1_LAYER_TOP, "test");

	struct wl_surface *popup_wl_surface = NULL;
	struct xdg_surface *popup_xdg_surface = NULL;
	struct xdg_popup *popup =
		create_client_popup(&client, &popup_wl_surface, &popup_xdg_surface);

	pump(&server, &client);
	assert(server.layer_surface != NULL);
	assert(server.xdg_popup != NULL);

	wlr_layer_surface_v1_destroy(server.layer_surface);
	wlr_xdg_popup_destroy(server.xdg_popup);
	assert(server.layer_surface == NULL);
	assert(server.xdg_popup == NULL);

	zwlr_layer_surface_v1_get_popup(layer_surface, popup);
	pump(&server, &client);

	assert(wl_display_get_error(client.display) == 0);
	assert(server.layer_new_popup_count == 0);

	xdg_popup_destroy(popup);
	xdg_surface_destroy(popup_xdg_surface);
	wl_surface_destroy(popup_wl_surface);
	zwlr_layer_surface_v1_destroy(layer_surface);
	wl_surface_destroy(layer_wl_surface);

	teardown_fixture(&server, &client);
}

static void test_get_popup_valid(void) {
	struct test_server server;
	struct test_client client;
	setup_fixture(&server, &client);

	struct wl_surface *layer_wl_surface =
		wl_compositor_create_surface(client.compositor);
	struct zwlr_layer_surface_v1 *layer_surface =
		zwlr_layer_shell_v1_get_layer_surface(client.layer_shell,
			layer_wl_surface, NULL, ZWLR_LAYER_SHELL_V1_LAYER_TOP, "test");

	struct wl_surface *popup_wl_surface = NULL;
	struct xdg_surface *popup_xdg_surface = NULL;
	struct xdg_popup *popup =
		create_client_popup(&client, &popup_wl_surface, &popup_xdg_surface);

	pump(&server, &client);
	assert(server.layer_surface != NULL);
	assert(server.xdg_popup != NULL);

	zwlr_layer_surface_v1_get_popup(layer_surface, popup);
	pump(&server, &client);

	assert(wl_display_get_error(client.display) == 0);
	assert(server.layer_new_popup_count == 1);
	assert(server.xdg_popup->parent == server.layer_surface->surface);
	assert(!wl_list_empty(&server.layer_surface->popups));

	xdg_popup_destroy(popup);
	xdg_surface_destroy(popup_xdg_surface);
	wl_surface_destroy(popup_wl_surface);
	zwlr_layer_surface_v1_destroy(layer_surface);
	wl_surface_destroy(layer_wl_surface);

	teardown_fixture(&server, &client);
}

int main(void) {
#ifdef NDEBUG
	fprintf(stderr, "NDEBUG must be disabled for tests\n");
	return 1;
#endif

	test_get_popup_inert_popup();
	test_get_popup_inert_parent();
	test_get_popup_both_inert();
	test_get_popup_valid();
	return 0;
}
