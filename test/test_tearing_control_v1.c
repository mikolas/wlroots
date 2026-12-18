#include <assert.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <wayland-client-core.h>
#include <wayland-client-protocol.h>
#include <wayland-server-core.h>
#include <wlr/types/wlr_compositor.h>
#include <wlr/types/wlr_tearing_control_v1.h>

#include "tearing-control-v1-client-protocol.h"

struct client_state {
	struct wl_compositor *compositor;
	struct wp_tearing_control_manager_v1 *tearing_manager;
};

struct server_state {
	struct wl_listener new_object;
	struct wl_listener set_hint;
	struct wl_listener destroy;
	struct wlr_tearing_control_v1 *hint;
	int set_hint_count;
	int destroy_count;
};

static void registry_handle_global(void *data, struct wl_registry *registry,
		uint32_t name, const char *interface, uint32_t version) {
	struct client_state *state = data;
	if (strcmp(interface, wl_compositor_interface.name) == 0) {
		state->compositor = wl_registry_bind(registry, name,
			&wl_compositor_interface, 1);
	} else if (strcmp(interface, wp_tearing_control_manager_v1_interface.name) == 0) {
		state->tearing_manager = wl_registry_bind(registry, name,
			&wp_tearing_control_manager_v1_interface, 1);
	}
}

static void registry_handle_global_remove(void *data,
		struct wl_registry *registry, uint32_t name) {
	// No-op
}

static const struct wl_registry_listener registry_listener = {
	.global = registry_handle_global,
	.global_remove = registry_handle_global_remove,
};

static void sync_handle_done(void *data, struct wl_callback *callback,
		uint32_t callback_data) {
	bool *done = data;
	*done = true;
	wl_callback_destroy(callback);
}

static const struct wl_callback_listener sync_listener = {
	.done = sync_handle_done,
};

static void roundtrip(struct wl_display *server_display,
		struct wl_display *client_display) {
	bool done = false;
	struct wl_callback *callback = wl_display_sync(client_display);
	assert(callback != NULL);
	wl_callback_add_listener(callback, &sync_listener, &done);

	struct wl_event_loop *loop = wl_display_get_event_loop(server_display);
	while (!done) {
		assert(wl_display_flush(client_display) >= 0);
		assert(wl_event_loop_dispatch(loop, 0) >= 0);
		wl_display_flush_clients(server_display);
		assert(wl_display_dispatch(client_display) >= 0);
	}
}

static void handle_hint_set_hint(struct wl_listener *listener, void *data) {
	struct server_state *state = wl_container_of(listener, state, set_hint);
	state->set_hint_count++;
}

static void handle_hint_destroy(struct wl_listener *listener, void *data) {
	struct server_state *state = wl_container_of(listener, state, destroy);
	wl_list_remove(&state->set_hint.link);
	wl_list_remove(&state->destroy.link);
	state->hint = NULL;
	state->destroy_count++;
}

static void handle_new_object(struct wl_listener *listener, void *data) {
	struct server_state *state = wl_container_of(listener, state, new_object);
	struct wlr_tearing_control_v1 *hint = data;

	state->hint = hint;
	state->set_hint.notify = handle_hint_set_hint;
	wl_signal_add(&hint->events.set_hint, &state->set_hint);
	state->destroy.notify = handle_hint_destroy;
	wl_signal_add(&hint->events.destroy, &state->destroy);
}

static void test_inert_tearing_control(void) {
	struct wl_display *server_display = wl_display_create();
	assert(server_display != NULL);

	struct wlr_compositor *compositor =
		wlr_compositor_create(server_display, 6, NULL);
	assert(compositor != NULL);

	struct wlr_tearing_control_manager_v1 *manager =
		wlr_tearing_control_manager_v1_create(server_display, 1);
	assert(manager != NULL);

	struct server_state server_state = {0};
	server_state.new_object.notify = handle_new_object;
	wl_signal_add(&manager->events.new_object, &server_state.new_object);

	int sv[2];
	assert(socketpair(AF_UNIX, SOCK_STREAM, 0, sv) == 0);

	struct wl_client *server_client = wl_client_create(server_display, sv[0]);
	assert(server_client != NULL);

	struct wl_display *client_display = wl_display_connect_to_fd(sv[1]);
	assert(client_display != NULL);

	struct client_state client_state = {0};
	struct wl_registry *registry = wl_display_get_registry(client_display);
	assert(registry != NULL);
	wl_registry_add_listener(registry, &registry_listener, &client_state);

	roundtrip(server_display, client_display);
	assert(client_state.compositor != NULL);
	assert(client_state.tearing_manager != NULL);

	struct wl_surface *surface =
		wl_compositor_create_surface(client_state.compositor);
	assert(surface != NULL);

	struct wp_tearing_control_v1 *tearing_control =
		wp_tearing_control_manager_v1_get_tearing_control(
			client_state.tearing_manager, surface);
	assert(tearing_control != NULL);

	// Active surface: setting hint and committing updates current hint
	wp_tearing_control_v1_set_presentation_hint(tearing_control,
		WP_TEARING_CONTROL_V1_PRESENTATION_HINT_ASYNC);
	wl_surface_commit(surface);
	roundtrip(server_display, client_display);

	assert(server_state.hint != NULL);
	assert(server_state.set_hint_count == 1);
	assert(wlr_tearing_control_manager_v1_surface_hint_from_surface(manager,
		server_state.hint->surface) ==
		WP_TEARING_CONTROL_V1_PRESENTATION_HINT_ASYNC);

	// Destroy wl_surface first, making wp_tearing_control_v1 inert
	wl_surface_destroy(surface);
	roundtrip(server_display, client_display);

	assert(server_state.hint == NULL);
	assert(server_state.destroy_count == 1);

	// Requests on the inert tearing control resource must be ignored safely
	wp_tearing_control_v1_set_presentation_hint(tearing_control,
		WP_TEARING_CONTROL_V1_PRESENTATION_HINT_ASYNC);
	wp_tearing_control_v1_set_presentation_hint(tearing_control,
		WP_TEARING_CONTROL_V1_PRESENTATION_HINT_VSYNC);
	roundtrip(server_display, client_display);

	assert(wl_display_get_error(client_display) == 0);
	assert(server_state.set_hint_count == 1);
	assert(server_state.destroy_count == 1);

	// Destroying the inert resource cleans up cleanly
	wp_tearing_control_v1_destroy(tearing_control);
	roundtrip(server_display, client_display);

	assert(wl_display_get_error(client_display) == 0);
	assert(server_state.destroy_count == 1);

	wp_tearing_control_manager_v1_destroy(client_state.tearing_manager);
	wl_compositor_destroy(client_state.compositor);
	wl_registry_destroy(registry);
	wl_display_disconnect(client_display);

	wl_list_remove(&server_state.new_object.link);
	wl_display_destroy_clients(server_display);
	wl_display_destroy(server_display);
}

int main(void) {
#ifdef NDEBUG
	fprintf(stderr, "NDEBUG must be disabled for tests\n");
	return 1;
#endif

	test_inert_tearing_control();
	return 0;
}
