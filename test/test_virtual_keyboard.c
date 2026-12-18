#include <assert.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>
#include <wayland-client.h>
#include <wayland-server-core.h>
#include <wlr/types/wlr_seat.h>
#include <wlr/types/wlr_virtual_keyboard_v1.h>
#include <xkbcommon/xkbcommon.h>
#include "virtual-keyboard-unstable-v1-client-protocol.h"

struct test_client {
	struct wl_display *display;
	struct wl_registry *registry;
	struct wl_seat *seat;
	struct zwp_virtual_keyboard_manager_v1 *vk_manager;
	struct zwp_virtual_keyboard_v1 *vk;
};

struct test_server {
	struct wl_display *display;
	struct wl_event_loop *loop;
	struct wlr_seat *seat;
	struct wlr_virtual_keyboard_manager_v1 *vk_manager;
	struct wl_listener new_vk;
	struct wl_listener vk_destroy;
	struct wl_listener vk_keymap;
	struct wlr_virtual_keyboard_v1 *vk;
	int keymap_events;
};

static int count_open_fds(void) {
	DIR *dir = opendir("/proc/self/fd");
	assert(dir != NULL);
	int count = 0;
	struct dirent *entry;
	while ((entry = readdir(dir)) != NULL) {
		if (entry->d_name[0] == '.') {
			continue;
		}
		count++;
	}
	closedir(dir);
	return count;
}

static int create_temp_file(const void *data, size_t len) {
	char tmpl[] = "/tmp/wlr-vk-test-XXXXXX";
	int fd = mkstemp(tmpl);
	assert(fd >= 0);
	unlink(tmpl);

	const char *p = data;
	size_t remaining = len;
	while (remaining > 0) {
		ssize_t n = write(fd, p, remaining);
		assert(n > 0);
		p += n;
		remaining -= (size_t)n;
	}
	assert(lseek(fd, 0, SEEK_SET) == 0);
	return fd;
}

static void handle_vk_destroy(struct wl_listener *listener, void *data) {
	struct test_server *server = wl_container_of(listener, server, vk_destroy);
	wl_list_remove(&server->vk_destroy.link);
	wl_list_remove(&server->vk_keymap.link);
	server->vk = NULL;
}

static void handle_vk_keymap(struct wl_listener *listener, void *data) {
	struct test_server *server = wl_container_of(listener, server, vk_keymap);
	server->keymap_events++;
}

static void handle_new_vk(struct wl_listener *listener, void *data) {
	struct test_server *server = wl_container_of(listener, server, new_vk);
	struct wlr_virtual_keyboard_v1 *vk = data;
	server->vk = vk;

	server->vk_destroy.notify = handle_vk_destroy;
	wl_signal_add(&vk->keyboard.base.events.destroy, &server->vk_destroy);

	server->vk_keymap.notify = handle_vk_keymap;
	wl_signal_add(&vk->keyboard.events.keymap, &server->vk_keymap);
}

static void registry_handle_global(void *data, struct wl_registry *registry,
		uint32_t name, const char *interface, uint32_t version) {
	struct test_client *client = data;
	if (strcmp(interface, wl_seat_interface.name) == 0) {
		client->seat = wl_registry_bind(registry, name, &wl_seat_interface, 1);
	} else if (strcmp(interface, zwp_virtual_keyboard_manager_v1_interface.name) == 0) {
		client->vk_manager = wl_registry_bind(registry, name,
			&zwp_virtual_keyboard_manager_v1_interface, 1);
	}
}

static void registry_handle_global_remove(void *data,
		struct wl_registry *registry, uint32_t name) {
	// Unused
}

static const struct wl_registry_listener registry_listener = {
	.global = registry_handle_global,
	.global_remove = registry_handle_global_remove,
};

static void pump(struct test_server *server, struct test_client *client) {
	for (int i = 0; i < 10; i++) {
		wl_display_flush(client->display);
		wl_event_loop_dispatch(server->loop, 0);
		wl_display_flush_clients(server->display);

		if (wl_display_prepare_read(client->display) == 0) {
			struct pollfd pfd = {
				.fd = wl_display_get_fd(client->display),
				.events = POLLIN,
			};
			if (poll(&pfd, 1, 0) > 0) {
				wl_display_read_events(client->display);
			} else {
				wl_display_cancel_read(client->display);
			}
		}
		wl_display_dispatch_pending(client->display);
	}
}

static void setup_env(struct test_server *server, struct test_client *client) {
	memset(server, 0, sizeof(*server));
	memset(client, 0, sizeof(*client));

	server->display = wl_display_create();
	assert(server->display != NULL);
	server->loop = wl_display_get_event_loop(server->display);
	server->seat = wlr_seat_create(server->display, "seat0");
	assert(server->seat != NULL);
	server->vk_manager = wlr_virtual_keyboard_manager_v1_create(server->display);
	assert(server->vk_manager != NULL);

	server->new_vk.notify = handle_new_vk;
	wl_signal_add(&server->vk_manager->events.new_virtual_keyboard, &server->new_vk);

	int sv[2];
	assert(socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, sv) == 0);
	assert(wl_client_create(server->display, sv[0]) != NULL);

	client->display = wl_display_connect_to_fd(sv[1]);
	assert(client->display != NULL);
	client->registry = wl_display_get_registry(client->display);
	wl_registry_add_listener(client->registry, &registry_listener, client);

	pump(server, client);
	assert(client->seat != NULL);
	assert(client->vk_manager != NULL);

	client->vk = zwp_virtual_keyboard_manager_v1_create_virtual_keyboard(
		client->vk_manager, client->seat);
	assert(client->vk != NULL);
	pump(server, client);
	assert(server->vk != NULL);
}

static void teardown_env(struct test_server *server, struct test_client *client) {
	if (client->vk != NULL) {
		zwp_virtual_keyboard_v1_destroy(client->vk);
	}
	if (client->vk_manager != NULL) {
		zwp_virtual_keyboard_manager_v1_destroy(client->vk_manager);
	}
	if (client->seat != NULL) {
		wl_seat_destroy(client->seat);
	}
	if (client->registry != NULL) {
		wl_registry_destroy(client->registry);
	}
	wl_display_disconnect(client->display);

	wl_event_loop_dispatch(server->loop, 0);
	wl_list_remove(&server->new_vk.link);
	if (server->seat != NULL) {
		wlr_seat_destroy(server->seat);
	}
	wl_display_destroy(server->display);
}

static void assert_protocol_error(struct test_client *client, uint32_t expected_code) {
	int err = wl_display_get_error(client->display);
	assert(err == EPROTO);
	const struct wl_interface *iface = NULL;
	uint32_t id = 0;
	uint32_t code = wl_display_get_protocol_error(client->display, &iface, &id);
	assert(code == expected_code);
}

static void test_truncated_zero_byte_keymap(void) {
	int fds_before = count_open_fds();
	struct test_server server;
	struct test_client client;
	setup_env(&server, &client);

	int fd = create_temp_file(NULL, 0);
	zwp_virtual_keyboard_v1_keymap(client.vk,
		WL_KEYBOARD_KEYMAP_FORMAT_XKB_V1, fd, 4096);
	close(fd);

	pump(&server, &client);
	assert_protocol_error(&client, ZWP_VIRTUAL_KEYBOARD_V1_ERROR_INVALID_KEYMAP_FORMAT);
	assert(server.keymap_events == 0);

	teardown_env(&server, &client);
	assert(count_open_fds() == fds_before);
}

static void test_partially_truncated_keymap(void) {
	int fds_before = count_open_fds();
	struct test_server server;
	struct test_client client;
	setup_env(&server, &client);

	const char partial[] = "xkb_keymap {};\n";
	int fd = create_temp_file(partial, sizeof(partial) - 1);
	zwp_virtual_keyboard_v1_keymap(client.vk,
		WL_KEYBOARD_KEYMAP_FORMAT_XKB_V1, fd, 4096);
	close(fd);

	pump(&server, &client);
	assert_protocol_error(&client, ZWP_VIRTUAL_KEYBOARD_V1_ERROR_INVALID_KEYMAP_FORMAT);
	assert(server.keymap_events == 0);

	teardown_env(&server, &client);
	assert(count_open_fds() == fds_before);
}

static void test_invalid_keymap_format_closes_fd(void) {
	int fds_before = count_open_fds();
	struct test_server server;
	struct test_client client;
	setup_env(&server, &client);

	int fd = create_temp_file("abc", 3);
	zwp_virtual_keyboard_v1_keymap(client.vk, 99, fd, 3);
	close(fd);

	pump(&server, &client);
	assert_protocol_error(&client, ZWP_VIRTUAL_KEYBOARD_V1_ERROR_INVALID_KEYMAP_FORMAT);
	assert(server.keymap_events == 0);

	teardown_env(&server, &client);
	assert(count_open_fds() == fds_before);
}

static void test_inert_keyboard_closes_fd(void) {
	int fds_before = count_open_fds();
	struct test_server server;
	struct test_client client;
	setup_env(&server, &client);

	// Destroying the seat makes the virtual keyboard resource inert (user_data == NULL)
	wlr_seat_destroy(server.seat);
	server.seat = NULL;
	assert(server.vk == NULL);
	pump(&server, &client);

	int fd = create_temp_file("abc", 3);
	zwp_virtual_keyboard_v1_keymap(client.vk,
		WL_KEYBOARD_KEYMAP_FORMAT_XKB_V1, fd, 3);
	close(fd);

	pump(&server, &client);
	assert(wl_display_get_error(client.display) == 0);

	teardown_env(&server, &client);
	assert(count_open_fds() == fds_before);
}

static void test_zero_size_xkb_keymap(void) {
	int fds_before = count_open_fds();
	struct test_server server;
	struct test_client client;
	setup_env(&server, &client);

	int fd = create_temp_file(NULL, 0);
	zwp_virtual_keyboard_v1_keymap(client.vk,
		WL_KEYBOARD_KEYMAP_FORMAT_XKB_V1, fd, 0);
	close(fd);

	pump(&server, &client);
	assert_protocol_error(&client, ZWP_VIRTUAL_KEYBOARD_V1_ERROR_INVALID_KEYMAP_FORMAT);
	assert(server.keymap_events == 0);

	teardown_env(&server, &client);
	assert(count_open_fds() == fds_before);
}

static void test_oversized_xkb_keymap(void) {
	int fds_before = count_open_fds();
	struct test_server server;
	struct test_client client;
	setup_env(&server, &client);

	int fd = create_temp_file(NULL, 0);
	zwp_virtual_keyboard_v1_keymap(client.vk,
		WL_KEYBOARD_KEYMAP_FORMAT_XKB_V1, fd, UINT32_MAX);
	close(fd);

	pump(&server, &client);
	assert_protocol_error(&client, ZWP_VIRTUAL_KEYBOARD_V1_ERROR_INVALID_KEYMAP_FORMAT);
	assert(server.keymap_events == 0);

	teardown_env(&server, &client);
	assert(count_open_fds() == fds_before);
}

static void test_non_seekable_pipe_fd(void) {
	int fds_before = count_open_fds();
	struct test_server server;
	struct test_client client;
	setup_env(&server, &client);

	int pipefd[2];
	assert(pipe(pipefd) == 0);
	const char buf[] = "dummy";
	assert(write(pipefd[1], buf, sizeof(buf)) == (ssize_t)sizeof(buf));
	zwp_virtual_keyboard_v1_keymap(client.vk,
		WL_KEYBOARD_KEYMAP_FORMAT_XKB_V1, pipefd[0], sizeof(buf));
	close(pipefd[0]);
	close(pipefd[1]);

	pump(&server, &client);
	assert_protocol_error(&client, ZWP_VIRTUAL_KEYBOARD_V1_ERROR_INVALID_KEYMAP_FORMAT);
	assert(server.keymap_events == 0);

	teardown_env(&server, &client);
	assert(count_open_fds() == fds_before);
}

static void test_valid_no_keymap(void) {
	int fds_before = count_open_fds();
	struct test_server server;
	struct test_client client;
	setup_env(&server, &client);

	int fd = create_temp_file(NULL, 0);
	zwp_virtual_keyboard_v1_keymap(client.vk,
		WL_KEYBOARD_KEYMAP_FORMAT_NO_KEYMAP, fd, 0);
	close(fd);

	pump(&server, &client);
	assert(wl_display_get_error(client.display) == 0);
	assert(server.vk != NULL);
	assert(server.vk->has_keymap);

	teardown_env(&server, &client);
	assert(count_open_fds() == fds_before);
}

static void test_valid_xkb_keymap(void) {
	int fds_before = count_open_fds();
	struct test_server server;
	struct test_client client;
	setup_env(&server, &client);

	struct xkb_context *ctx = xkb_context_new(XKB_CONTEXT_NO_FLAGS);
	assert(ctx != NULL);
	struct xkb_keymap *km = xkb_keymap_new_from_names(ctx, NULL,
		XKB_KEYMAP_COMPILE_NO_FLAGS);
	assert(km != NULL);
	char *km_str = xkb_keymap_get_as_string(km, XKB_KEYMAP_FORMAT_TEXT_V1);
	assert(km_str != NULL);
	size_t km_size = strlen(km_str) + 1;

	int fd = create_temp_file(km_str, km_size);
	zwp_virtual_keyboard_v1_keymap(client.vk,
		WL_KEYBOARD_KEYMAP_FORMAT_XKB_V1, fd, km_size);
	close(fd);

	pump(&server, &client);
	assert(wl_display_get_error(client.display) == 0);
	assert(server.vk != NULL);
	assert(server.vk->has_keymap);
	assert(server.vk->keyboard.keymap != NULL);
	assert(server.keymap_events == 1);

	free(km_str);
	xkb_keymap_unref(km);
	xkb_context_unref(ctx);

	teardown_env(&server, &client);
	assert(count_open_fds() == fds_before);
}

int main(void) {
	test_truncated_zero_byte_keymap();
	test_partially_truncated_keymap();
	test_invalid_keymap_format_closes_fd();
	test_inert_keyboard_closes_fd();
	test_zero_size_xkb_keymap();
	test_oversized_xkb_keymap();
	test_non_seekable_pipe_fd();
	test_valid_no_keymap();
	test_valid_xkb_keymap();
	return 0;
}
