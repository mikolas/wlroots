#include <assert.h>
#include <fcntl.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>
#include <wayland-server-core.h>

#include "../types/wlr_drm_lease_v1.c"

/* Mock DRM backend and utility symbols required by wlr_drm_lease_v1.c */

void _wlr_log(enum wlr_log_importance verbosity, const char *format, ...) {
	(void)verbosity;
	(void)format;
}

void wlr_global_destroy_safe(struct wl_global *global) {
	wl_global_destroy(global);
}

bool wlr_backend_is_multi(struct wlr_backend *backend) {
	return false;
}

void wlr_multi_for_each_backend(struct wlr_backend *backend,
		void (*callback)(struct wlr_backend *backend, void *data), void *data) {
	(void)backend;
	(void)callback;
	(void)data;
}

bool wlr_backend_is_drm(struct wlr_backend *backend) {
	return backend != NULL;
}

struct wlr_drm_backend *get_drm_backend_from_backend(
		struct wlr_backend *wlr_backend) {
	struct wlr_drm_backend *drm = NULL;
	return wl_container_of(wlr_backend, drm, backend);
}

bool wlr_output_is_drm(struct wlr_output *output) {
	return output != NULL;
}

uint32_t wlr_drm_connector_get_id(struct wlr_output *output) {
	return (uint32_t)(uintptr_t)output;
}

int wlr_drm_backend_get_non_master_fd(struct wlr_backend *backend) {
	(void)backend;
	return open("/dev/null", O_RDONLY);
}

static size_t g_create_lease_calls = 0;

struct wlr_drm_lease *wlr_drm_create_lease(struct wlr_output **outputs,
		size_t n_outputs, int *lease_fd) {
	g_create_lease_calls++;
	for (size_t i = 0; i < n_outputs; ++i) {
		assert(outputs[i] != NULL);
		assert(outputs[i]->name != NULL);
	}

	struct wlr_drm_lease *lease = calloc(1, sizeof(*lease));
	assert(lease != NULL);
	lease->fd = open("/dev/null", O_RDONLY);
	assert(lease->fd >= 0);
	lease->lessee_id = 1;
	wl_signal_init(&lease->events.destroy);

	*lease_fd = dup(lease->fd);
	assert(*lease_fd >= 0);
	return lease;
}

void wlr_drm_lease_terminate(struct wlr_drm_lease *lease) {
	wl_signal_emit_mutable(&lease->events.destroy, NULL);
	close(lease->fd);
	free(lease);
}

struct test_request_handler {
	struct wl_listener listener;
	size_t count;
	bool grant;
};

static void handle_lease_request(struct wl_listener *listener, void *data) {
	struct test_request_handler *handler =
		wl_container_of(listener, handler, listener);
	struct wlr_drm_lease_request_v1 *request = data;
	handler->count++;
	if (handler->grant) {
		struct wlr_drm_lease_v1 *lease = wlr_drm_lease_request_v1_grant(request);
		assert(lease != NULL);
	} else {
		wlr_drm_lease_request_v1_reject(request);
	}
}

struct test_client {
	int client_fd;
	struct wl_client *wl_client;
	struct wl_resource *device_resource;
};

static void set_nonblocking(int fd) {
	int flags = fcntl(fd, F_GETFL, 0);
	assert(flags >= 0);
	assert(fcntl(fd, F_SETFL, flags | O_NONBLOCK) == 0);
}

static void drain_fd(int fd) {
	char buf[256];
	while (read(fd, buf, sizeof(buf)) > 0) {
	}
}

static struct test_client create_test_client(struct wl_display *display,
		struct wlr_drm_lease_device_v1 *device, uint32_t device_id) {
	int sv[2];
	assert(socketpair(AF_UNIX, SOCK_STREAM, 0, sv) == 0);
	set_nonblocking(sv[1]);

	struct wl_client *client = wl_client_create(display, sv[0]);
	assert(client != NULL);

	lease_device_bind(client, device, DRM_LEASE_DEVICE_V1_VERSION, device_id);

	struct wl_resource *device_res = wl_client_get_object(client, device_id);
	assert(device_res != NULL);

	return (struct test_client){
		.client_fd = sv[1],
		.wl_client = client,
		.device_resource = device_res,
	};
}

static void destroy_test_client(struct test_client *tc) {
	wl_client_destroy(tc->wl_client);
	close(tc->client_fd);
}

static struct wl_resource *find_connector_resource(
		struct wlr_drm_lease_device_v1 *device, struct wlr_output *output,
		struct wl_client *client) {
	struct wlr_drm_lease_connector_v1 *conn;
	wl_list_for_each(conn, &device->connectors, link) {
		if (conn->output != output) {
			continue;
		}
		struct wl_resource *res;
		wl_resource_for_each(res, &conn->resources) {
			if (wl_resource_get_client(res) == client) {
				return res;
			}
		}
	}
	return NULL;
}

static void init_drm_backend(struct wlr_drm_backend *drm) {
	memset(drm, 0, sizeof(*drm));
	drm->name = "card0";
	wl_signal_init(&drm->backend.events.destroy);
}

static void init_output(struct wlr_output *output, struct wlr_backend *backend,
		char *name, char *description) {
	memset(output, 0, sizeof(*output));
	output->backend = backend;
	output->name = name;
	output->description = description;
	wl_signal_init(&output->events.destroy);
}

/*
 * Regression test: withdrawing a connector after it has been added to a
 * pending lease request must invalidate the request so submit sends finished
 * and never dereferences the freed connector.
 */
static void test_withdraw_invalidates_pending_request(void) {
	struct wl_display *display = wl_display_create();
	assert(display != NULL);

	struct wlr_drm_backend drm;
	init_drm_backend(&drm);

	struct wlr_drm_lease_v1_manager *manager =
		wlr_drm_lease_v1_manager_create(display, &drm.backend);
	assert(manager != NULL);

	struct wlr_drm_lease_device_v1 *device =
		wl_container_of(manager->devices.next, device, link);

	struct test_request_handler handler = {
		.listener = { .notify = handle_lease_request },
		.count = 0,
		.grant = true,
	};
	wl_signal_add(&manager->events.request, &handler.listener);

	struct wlr_output output;
	init_output(&output, &drm.backend, "DP-1", "Test DP-1");
	assert(wlr_drm_lease_v1_manager_offer_output(manager, &output));

	struct test_client tc = create_test_client(display, device, 2);
	struct wl_resource *conn_res =
		find_connector_resource(device, &output, tc.wl_client);
	assert(conn_res != NULL);

	/* Client creates lease request and adds the offered connector */
	lease_device_impl.create_lease_request(tc.wl_client, tc.device_resource, 3);
	struct wl_resource *req_res = wl_client_get_object(tc.wl_client, 3);
	assert(req_res != NULL);

	lease_request_impl.request_connector(tc.wl_client, req_res, conn_res);

	/* Connector is withdrawn before submit (frees wlr_drm_lease_connector_v1) */
	wlr_drm_lease_v1_manager_withdraw_output(manager, &output);

	struct wlr_drm_lease_request_v1 *req = wl_resource_get_user_data(req_res);
	assert(req != NULL);
	assert(req->invalid);
	assert(req->connectors == NULL);
	assert(req->n_connectors == 0);

	wl_client_flush(tc.wl_client);
	drain_fd(tc.client_fd);

	/* Client submits the pending request: must send finished, never emit request */
	lease_request_impl.submit(tc.wl_client, req_res, 4);
	assert(handler.count == 0);

	wl_client_flush(tc.wl_client);
	uint32_t msg[2] = {0};
	ssize_t n = read(tc.client_fd, msg, sizeof(msg));
	assert(n == (ssize_t)sizeof(msg));
	assert(msg[0] == 4);
	assert((msg[1] & 0xffffu) == WP_DRM_LEASE_V1_FINISHED);

	destroy_test_client(&tc);
	wl_list_remove(&handler.listener.link);
	wl_display_destroy(display);
}

/*
 * Edge cases:
 * - Multiple clients with pending requests referencing the same withdrawn connector
 * - A request referencing both a withdrawn connector and a still-valid connector
 * - Requesting another connector after invalidation does not re-populate connectors
 */
static void test_multiple_requests_and_mixed_connectors(void) {
	struct wl_display *display = wl_display_create();
	assert(display != NULL);

	struct wlr_drm_backend drm;
	init_drm_backend(&drm);

	struct wlr_drm_lease_v1_manager *manager =
		wlr_drm_lease_v1_manager_create(display, &drm.backend);
	assert(manager != NULL);

	struct wlr_drm_lease_device_v1 *device =
		wl_container_of(manager->devices.next, device, link);

	struct test_request_handler handler = {
		.listener = { .notify = handle_lease_request },
		.count = 0,
		.grant = true,
	};
	wl_signal_add(&manager->events.request, &handler.listener);

	struct wlr_output output1, output2;
	init_output(&output1, &drm.backend, "DP-1", "Test DP-1");
	init_output(&output2, &drm.backend, "DP-2", "Test DP-2");
	assert(wlr_drm_lease_v1_manager_offer_output(manager, &output1));
	assert(wlr_drm_lease_v1_manager_offer_output(manager, &output2));

	struct test_client tc1 = create_test_client(display, device, 2);
	struct test_client tc2 = create_test_client(display, device, 2);

	struct wl_resource *c1_out1 = find_connector_resource(device, &output1, tc1.wl_client);
	struct wl_resource *c1_out2 = find_connector_resource(device, &output2, tc1.wl_client);
	struct wl_resource *c2_out1 = find_connector_resource(device, &output1, tc2.wl_client);
	assert(c1_out1 && c1_out2 && c2_out1);

	/* Client 1 requests both output1 and output2 */
	lease_device_impl.create_lease_request(tc1.wl_client, tc1.device_resource, 3);
	struct wl_resource *req1_res = wl_client_get_object(tc1.wl_client, 3);
	lease_request_impl.request_connector(tc1.wl_client, req1_res, c1_out1);
	lease_request_impl.request_connector(tc1.wl_client, req1_res, c1_out2);

	/* Client 2 requests output1 */
	lease_device_impl.create_lease_request(tc2.wl_client, tc2.device_resource, 3);
	struct wl_resource *req2_res = wl_client_get_object(tc2.wl_client, 3);
	lease_request_impl.request_connector(tc2.wl_client, req2_res, c2_out1);

	/* Withdraw output1: both requests must become invalid */
	wlr_drm_lease_v1_manager_withdraw_output(manager, &output1);

	struct wlr_drm_lease_request_v1 *req1 = wl_resource_get_user_data(req1_res);
	struct wlr_drm_lease_request_v1 *req2 = wl_resource_get_user_data(req2_res);
	assert(req1->invalid && req1->connectors == NULL && req1->n_connectors == 0);
	assert(req2->invalid && req2->connectors == NULL && req2->n_connectors == 0);

	/* Subsequent request_connector on an invalidated request is safely ignored */
	lease_request_impl.request_connector(tc1.wl_client, req1_res, c1_out2);
	assert(req1->invalid && req1->connectors == NULL && req1->n_connectors == 0);

	/* Submit both requests: neither emits manager->events.request */
	lease_request_impl.submit(tc1.wl_client, req1_res, 4);
	lease_request_impl.submit(tc2.wl_client, req2_res, 4);
	assert(handler.count == 0);

	/* Withdrawing remaining output2 is safe */
	wlr_drm_lease_v1_manager_withdraw_output(manager, &output2);

	destroy_test_client(&tc1);
	destroy_test_client(&tc2);
	wl_list_remove(&handler.listener.link);
	wl_display_destroy(display);
}

/*
 * Control test: valid lease request continues to emit manager->events.request
 * and can be granted normally.
 */
static void test_valid_lease_request_grant(void) {
	struct wl_display *display = wl_display_create();
	assert(display != NULL);

	struct wlr_drm_backend drm;
	init_drm_backend(&drm);

	struct wlr_drm_lease_v1_manager *manager =
		wlr_drm_lease_v1_manager_create(display, &drm.backend);
	assert(manager != NULL);

	struct wlr_drm_lease_device_v1 *device =
		wl_container_of(manager->devices.next, device, link);

	struct test_request_handler handler = {
		.listener = { .notify = handle_lease_request },
		.count = 0,
		.grant = true,
	};
	wl_signal_add(&manager->events.request, &handler.listener);

	struct wlr_output output;
	init_output(&output, &drm.backend, "DP-1", "Test DP-1");
	assert(wlr_drm_lease_v1_manager_offer_output(manager, &output));

	struct test_client tc = create_test_client(display, device, 2);
	struct wl_resource *conn_res =
		find_connector_resource(device, &output, tc.wl_client);
	assert(conn_res != NULL);

	lease_device_impl.create_lease_request(tc.wl_client, tc.device_resource, 3);
	struct wl_resource *req_res = wl_client_get_object(tc.wl_client, 3);

	lease_request_impl.request_connector(tc.wl_client, req_res, conn_res);

	size_t prev_calls = g_create_lease_calls;
	lease_request_impl.submit(tc.wl_client, req_res, 4);
	assert(handler.count == 1);
	assert(g_create_lease_calls == prev_calls + 1);

	destroy_test_client(&tc);
	wl_list_remove(&handler.listener.link);
	wl_display_destroy(display);
}

int main(void) {
#ifdef NDEBUG
	fprintf(stderr, "NDEBUG must be disabled for tests\n");
	return 1;
#endif

	test_withdraw_invalidates_pending_request();
	test_multiple_requests_and_mixed_connectors();
	test_valid_lease_request_grant();
	return 0;
}
