#include <assert.h>
#include <poll.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>
#include <wayland-client-core.h>
#include <wayland-client-protocol.h>
#include <wayland-server-core.h>
#include <wlr/types/wlr_seat.h>
#include <wlr/types/wlr_transient_seat_v1.h>
#include "ext-transient-seat-v1-client-protocol.h"

struct server_state {
	struct wl_display *display;
	struct wlr_transient_seat_manager_v1 *manager;
	struct wl_listener create_seat;
	struct wl_listener seat_destroy;
	struct wlr_seat *seat;
	bool deny;
	bool seat_destroyed;
};

struct client_state {
	struct wl_display *display;
	struct wl_registry *registry;
	struct ext_transient_seat_manager_v1 *manager;
	struct ext_transient_seat_v1 *transient_seat;
	bool ready;
	bool denied;
	uint32_t global_name;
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

static void server_handle_seat_destroy(struct wl_listener *listener, void *data) {
	struct server_state *server = wl_container_of(listener, server, seat_destroy);
	wl_list_remove(&server->seat_destroy.link);
	wl_list_init(&server->seat_destroy.link);
	server->seat = NULL;
	server->seat_destroyed = true;
}

static void server_handle_create_seat(struct wl_listener *listener, void *data) {
	struct server_state *server = wl_container_of(listener, server, create_seat);
	struct wlr_transient_seat_v1 *ts = data;

	if (server->deny) {
		wlr_transient_seat_v1_deny(ts);
		return;
	}

	server->seat = wlr_seat_create(server->display, "transient-seat-test");
	assert(server->seat != NULL);

	server->seat_destroy.notify = server_handle_seat_destroy;
	wl_signal_add(&server->seat->events.destroy, &server->seat_destroy);

	wlr_transient_seat_v1_ready(ts, server->seat);
}

static void registry_handle_global(void *data, struct wl_registry *registry,
		uint32_t name, const char *interface, uint32_t version) {
	struct client_state *client = data;
	if (strcmp(interface, ext_transient_seat_manager_v1_interface.name) == 0) {
		client->manager = wl_registry_bind(registry, name,
			&ext_transient_seat_manager_v1_interface, 1);
	}
}

static void registry_handle_global_remove(void *data, struct wl_registry *registry,
		uint32_t name) {
}

static const struct wl_registry_listener registry_listener = {
	.global = registry_handle_global,
	.global_remove = registry_handle_global_remove,
};

static void transient_seat_handle_ready(void *data,
		struct ext_transient_seat_v1 *ts, uint32_t global_name) {
	struct client_state *client = data;
	client->ready = true;
	client->global_name = global_name;
}

static void transient_seat_handle_denied(void *data,
		struct ext_transient_seat_v1 *ts) {
	struct client_state *client = data;
	client->denied = true;
}

static const struct ext_transient_seat_v1_listener transient_seat_listener = {
	.ready = transient_seat_handle_ready,
	.denied = transient_seat_handle_denied,
};

static void setup_pair(struct server_state *server, struct client_state *client,
		bool deny) {
	*server = (struct server_state){
		.deny = deny,
	};
	*client = (struct client_state){0};

	server->display = wl_display_create();
	assert(server->display != NULL);

	server->manager = wlr_transient_seat_manager_v1_create(server->display);
	assert(server->manager != NULL);

	wl_list_init(&server->seat_destroy.link);
	server->create_seat.notify = server_handle_create_seat;
	wl_signal_add(&server->manager->events.create_seat, &server->create_seat);

	int fds[2];
	assert(socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, fds) == 0);

	struct wl_client *wl_client = wl_client_create(server->display, fds[0]);
	assert(wl_client != NULL);

	client->display = wl_display_connect_to_fd(fds[1]);
	assert(client->display != NULL);

	client->registry = wl_display_get_registry(client->display);
	assert(client->registry != NULL);
	wl_registry_add_listener(client->registry, &registry_listener, client);

	pump_roundtrip(server->display, client->display);
	assert(client->manager != NULL);

	client->transient_seat = ext_transient_seat_manager_v1_create(client->manager);
	assert(client->transient_seat != NULL);
	ext_transient_seat_v1_add_listener(client->transient_seat,
		&transient_seat_listener, client);

	pump_roundtrip(server->display, client->display);
}

static void teardown_pair(struct server_state *server, struct client_state *client) {
	if (client->transient_seat != NULL) {
		ext_transient_seat_v1_destroy(client->transient_seat);
		client->transient_seat = NULL;
	}
	if (client->manager != NULL) {
		ext_transient_seat_manager_v1_destroy(client->manager);
		client->manager = NULL;
	}
	if (client->registry != NULL) {
		wl_registry_destroy(client->registry);
		client->registry = NULL;
	}
	if (client->display != NULL) {
		wl_display_disconnect(client->display);
		client->display = NULL;
	}

	struct wl_event_loop *loop = wl_display_get_event_loop(server->display);
	assert(wl_event_loop_dispatch(loop, 0) >= 0);

	wl_list_remove(&server->seat_destroy.link);
	wl_list_remove(&server->create_seat.link);
	wl_display_destroy(server->display);
	server->display = NULL;
}

static void test_inert_resource_destroy(void) {
	struct server_state server;
	struct client_state client;
	setup_pair(&server, &client, false);

	assert(client.ready);
	assert(client.global_name != 0);
	assert(server.seat != NULL);

	// Server destroys wlr_seat externally, making the transient seat inert
	wlr_seat_destroy(server.seat);
	assert(server.seat_destroyed);
	assert(server.seat == NULL);

	// Client explicitly destroys the now-inert ext_transient_seat_v1 resource
	ext_transient_seat_v1_destroy(client.transient_seat);
	client.transient_seat = NULL;
	pump_roundtrip(server.display, client.display);

	teardown_pair(&server, &client);
}

static void test_inert_client_disconnect(void) {
	struct server_state server;
	struct client_state client;
	setup_pair(&server, &client, false);

	assert(client.ready);
	assert(server.seat != NULL);

	// Server destroys wlr_seat externally, making the transient seat inert
	wlr_seat_destroy(server.seat);
	assert(server.seat_destroyed);

	// Client disconnects abruptly without sending ext_transient_seat_v1.destroy
	wl_proxy_destroy((struct wl_proxy *)client.transient_seat);
	client.transient_seat = NULL;
	wl_proxy_destroy((struct wl_proxy *)client.manager);
	client.manager = NULL;
	wl_registry_destroy(client.registry);
	client.registry = NULL;
	wl_display_disconnect(client.display);
	client.display = NULL;

	struct wl_event_loop *loop = wl_display_get_event_loop(server.display);
	assert(wl_event_loop_dispatch(loop, 0) >= 0);

	teardown_pair(&server, &client);
}

static void test_normal_client_destroy(void) {
	struct server_state server;
	struct client_state client;
	setup_pair(&server, &client, false);

	assert(client.ready);
	assert(server.seat != NULL);

	// Client destroys the transient seat, which should destroy the wlr_seat
	ext_transient_seat_v1_destroy(client.transient_seat);
	client.transient_seat = NULL;
	pump_roundtrip(server.display, client.display);

	assert(server.seat_destroyed);
	assert(server.seat == NULL);

	teardown_pair(&server, &client);
}

static void test_denied_transient_seat(void) {
	struct server_state server;
	struct client_state client;
	setup_pair(&server, &client, true);

	assert(client.denied);
	assert(!client.ready);
	assert(server.seat == NULL);

	ext_transient_seat_v1_destroy(client.transient_seat);
	client.transient_seat = NULL;
	pump_roundtrip(server.display, client.display);

	teardown_pair(&server, &client);
}

int main(void) {
#ifdef NDEBUG
	fprintf(stderr, "NDEBUG must be disabled for tests\n");
	return 1;
#endif

	test_inert_resource_destroy();
	test_inert_client_disconnect();
	test_normal_client_destroy();
	test_denied_transient_seat();
	return 0;
}
