#define _POSIX_C_SOURCE 200809L
#include <assert.h>
#include <drm_fourcc.h>
#include <errno.h>
#include <limits.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>
#include <wayland-server-core.h>
#include <wayland-server-protocol.h>
#include <wlr/interfaces/wlr_buffer.h>
#include <wlr/interfaces/wlr_output.h>
#include <wlr/render/allocator.h>
#include <wlr/render/drm_format_set.h>
#include <wlr/render/interface.h>
#include <wlr/render/swapchain.h>
#include <wlr/types/wlr_screencopy_v1.h>
#include <wlr/types/wlr_shm.h>

// Wayland wire-protocol opcodes (from wayland.xml and wlr-screencopy-unstable-v1.xml)
#define WL_DISPLAY_ID 1
#define WL_DISPLAY_GET_REGISTRY 1
#define WL_REGISTRY_BIND 0
#define WL_REGISTRY_GLOBAL_EVENT 0

#define WL_SHM_CREATE_POOL 0
#define WL_SHM_POOL_CREATE_BUFFER 0
#define WL_SHM_POOL_DESTROY 1
#define WL_BUFFER_DESTROY 0

#define SCREENCOPY_MGR_CAPTURE_OUTPUT 0
#define SCREENCOPY_MGR_CAPTURE_OUTPUT_REGION 1

#define SCREENCOPY_FRAME_COPY 0
#define SCREENCOPY_FRAME_DESTROY 1

#define SCREENCOPY_FRAME_EVENT_BUFFER 0
#define SCREENCOPY_FRAME_EVENT_FLAGS 1
#define SCREENCOPY_FRAME_EVENT_READY 2
#define SCREENCOPY_FRAME_EVENT_FAILED 3
#define SCREENCOPY_FRAME_EVENT_LINUX_DMABUF 5
#define SCREENCOPY_FRAME_EVENT_BUFFER_DONE 6

struct test_buffer {
	struct wlr_buffer base;
	uint8_t *data;
	size_t stride;
};

static void test_buffer_destroy(struct wlr_buffer *wlr_buffer) {
	struct test_buffer *buf = wl_container_of(wlr_buffer, buf, base);
	free(buf->data);
	free(buf);
}

static bool test_buffer_begin_data_ptr_access(struct wlr_buffer *wlr_buffer,
		uint32_t flags, void **data, uint32_t *format, size_t *stride) {
	struct test_buffer *buf = wl_container_of(wlr_buffer, buf, base);
	*data = buf->data;
	*format = DRM_FORMAT_XRGB8888;
	*stride = buf->stride;
	return true;
}

static void test_buffer_end_data_ptr_access(struct wlr_buffer *wlr_buffer) {
	// no-op
}

static const struct wlr_buffer_impl test_buffer_impl = {
	.destroy = test_buffer_destroy,
	.begin_data_ptr_access = test_buffer_begin_data_ptr_access,
	.end_data_ptr_access = test_buffer_end_data_ptr_access,
};

static struct wlr_buffer *test_buffer_create(int width, int height) {
	struct test_buffer *buf = calloc(1, sizeof(*buf));
	assert(buf != NULL);
	buf->stride = (size_t)width * 4;
	buf->data = calloc((size_t)height, buf->stride);
	assert(buf->data != NULL);
	wlr_buffer_init(&buf->base, &test_buffer_impl, width, height);
	return &buf->base;
}

static struct wlr_buffer *test_allocator_create_buffer(struct wlr_allocator *alloc,
		int width, int height, const struct wlr_drm_format *format) {
	return test_buffer_create(width, height);
}

static void test_allocator_destroy(struct wlr_allocator *alloc) {
	// Embedded in test_env, no-op
}

static const struct wlr_allocator_interface test_allocator_impl = {
	.create_buffer = test_allocator_create_buffer,
	.destroy = test_allocator_destroy,
};

struct test_renderer {
	struct wlr_renderer base;
	int read_pixels_calls;
	struct wlr_box last_src_box;
};

struct test_texture {
	struct wlr_texture base;
	struct test_renderer *renderer;
};

static bool test_texture_read_pixels(struct wlr_texture *wlr_texture,
		const struct wlr_texture_read_pixels_options *options) {
	struct test_texture *tex = wl_container_of(wlr_texture, tex, base);
	tex->renderer->read_pixels_calls++;
	wlr_texture_read_pixels_options_get_src_box(options, wlr_texture,
		&tex->renderer->last_src_box);
	return true;
}

static uint32_t test_texture_preferred_read_format(struct wlr_texture *wlr_texture) {
	return DRM_FORMAT_XRGB8888;
}

static void test_texture_destroy(struct wlr_texture *wlr_texture) {
	struct test_texture *tex = wl_container_of(wlr_texture, tex, base);
	free(tex);
}

static const struct wlr_texture_impl test_texture_impl = {
	.read_pixels = test_texture_read_pixels,
	.preferred_read_format = test_texture_preferred_read_format,
	.destroy = test_texture_destroy,
};

static struct wlr_texture *test_renderer_texture_from_buffer(
		struct wlr_renderer *wlr_renderer, struct wlr_buffer *buffer) {
	struct test_renderer *renderer = wl_container_of(wlr_renderer, renderer, base);
	struct test_texture *tex = calloc(1, sizeof(*tex));
	assert(tex != NULL);
	tex->renderer = renderer;
	wlr_texture_init(&tex->base, wlr_renderer, &test_texture_impl,
		buffer->width, buffer->height);
	return &tex->base;
}

static const struct wlr_drm_format_set *test_renderer_get_texture_formats(
		struct wlr_renderer *renderer, uint32_t buffer_caps) {
	return NULL;
}

static struct wlr_render_pass *test_renderer_begin_buffer_pass(
		struct wlr_renderer *renderer, struct wlr_buffer *buffer,
		const struct wlr_buffer_pass_options *options) {
	return NULL;
}

static const struct wlr_renderer_impl test_renderer_impl = {
	.get_texture_formats = test_renderer_get_texture_formats,
	.texture_from_buffer = test_renderer_texture_from_buffer,
	.begin_buffer_pass = test_renderer_begin_buffer_pass,
};

static bool test_output_commit(struct wlr_output *output,
		const struct wlr_output_state *state) {
	return true;
}

static void test_output_destroy(struct wlr_output *output) {
	// Embedded in test_env, no-op
}

static const struct wlr_output_impl test_output_impl = {
	.destroy = test_output_destroy,
	.commit = test_output_commit,
};

struct frame_events {
	bool got_buffer;
	uint32_t buffer_format;
	uint32_t buffer_width;
	uint32_t buffer_height;
	uint32_t buffer_stride;
	bool got_buffer_done;
	bool got_flags;
	bool got_ready;
	bool got_failed;
};

struct test_env {
	struct wl_display *display;
	struct wl_event_loop *loop;
	struct wlr_screencopy_manager_v1 *manager;
	struct wlr_allocator allocator;
	struct test_renderer renderer;
	struct wlr_output output;
	struct wl_client *client;
	int client_fd;

	uint32_t next_id;
	uint32_t registry_id;
	uint32_t output_global;
	uint32_t output_id;
	uint32_t mgr_global;
	uint32_t mgr_id;
	uint32_t shm_global;
	uint32_t shm_id;
};

static void send_msg(int fd, const uint32_t *words, size_t n_words, int attach_fd) {
	struct iovec iov = {
		.iov_base = (void *)words,
		.iov_len = n_words * sizeof(uint32_t),
	};
	struct msghdr msg = {
		.msg_iov = &iov,
		.msg_iovlen = 1,
	};
	char cmsg_buf[CMSG_SPACE(sizeof(int))] = {0};
	if (attach_fd >= 0) {
		msg.msg_control = cmsg_buf;
		msg.msg_controllen = sizeof(cmsg_buf);
		struct cmsghdr *cmsg = CMSG_FIRSTHDR(&msg);
		cmsg->cmsg_level = SOL_SOCKET;
		cmsg->cmsg_type = SCM_RIGHTS;
		cmsg->cmsg_len = CMSG_LEN(sizeof(int));
		memcpy(CMSG_DATA(cmsg), &attach_fd, sizeof(int));
	}
	ssize_t n = sendmsg(fd, &msg, 0);
	assert(n == (ssize_t)(n_words * sizeof(uint32_t)));
}

static void dispatch_and_flush(struct test_env *env) {
	wl_event_loop_dispatch(env->loop, 0);
	wl_display_flush_clients(env->display);
}

static size_t read_all_events(int fd, uint8_t *buf, size_t cap) {
	size_t total = 0;
	while (total < cap) {
		ssize_t n = recv(fd, buf + total, cap - total, MSG_DONTWAIT);
		if (n <= 0) {
			break;
		}
		total += (size_t)n;
	}
	return total;
}

static void parse_frame_events(const uint8_t *buf, size_t len, uint32_t frame_id,
		struct frame_events *ev) {
	size_t off = 0;
	while (off + 8 <= len) {
		uint32_t obj_id, size_op;
		memcpy(&obj_id, buf + off, 4);
		memcpy(&size_op, buf + off + 4, 4);
		uint32_t size = size_op >> 16;
		uint32_t opcode = size_op & 0xffff;
		assert(size >= 8 && off + size <= len);

		if (obj_id == frame_id) {
			switch (opcode) {
			case SCREENCOPY_FRAME_EVENT_BUFFER:
				assert(size == 24);
				ev->got_buffer = true;
				memcpy(&ev->buffer_format, buf + off + 8, 4);
				memcpy(&ev->buffer_width, buf + off + 12, 4);
				memcpy(&ev->buffer_height, buf + off + 16, 4);
				memcpy(&ev->buffer_stride, buf + off + 20, 4);
				break;
			case SCREENCOPY_FRAME_EVENT_FLAGS:
				ev->got_flags = true;
				break;
			case SCREENCOPY_FRAME_EVENT_READY:
				ev->got_ready = true;
				break;
			case SCREENCOPY_FRAME_EVENT_FAILED:
				ev->got_failed = true;
				break;
			case SCREENCOPY_FRAME_EVENT_BUFFER_DONE:
				ev->got_buffer_done = true;
				break;
			default:
				break;
			}
		}
		off += size;
	}
}

static void send_registry_bind(int fd, uint32_t registry_id, uint32_t name,
		const char *iface, uint32_t version, uint32_t new_id) {
	uint32_t str_len = (uint32_t)strlen(iface) + 1;
	uint32_t padded = (str_len + 3) & ~3u;
	uint32_t total_words = 2 + 1 + 1 + (padded / 4) + 1 + 1;
	uint32_t words[64] = {0};
	assert(total_words <= 64);

	words[0] = registry_id;
	words[1] = ((total_words * 4) << 16) | WL_REGISTRY_BIND;
	words[2] = name;
	words[3] = str_len;
	memcpy(&words[4], iface, str_len);
	words[4 + (padded / 4)] = version;
	words[5 + (padded / 4)] = new_id;

	send_msg(fd, words, total_words, -1);
}

static void env_set_output_config(struct test_env *env, int width, int height,
		float scale, enum wl_output_transform transform) {
	env->output.width = width;
	env->output.height = height;
	env->output.scale = scale;
	env->output.transform = transform;

	wlr_swapchain_destroy(env->output.swapchain);
	uint64_t mod = DRM_FORMAT_MOD_LINEAR;
	struct wlr_drm_format fmt = {
		.format = DRM_FORMAT_XRGB8888,
		.len = 1,
		.capacity = 1,
		.modifiers = &mod,
	};
	env->output.swapchain = wlr_swapchain_create(&env->allocator,
		width, height, &fmt);
	assert(env->output.swapchain != NULL);
}

static void env_init(struct test_env *env, int width, int height,
		float scale, enum wl_output_transform transform) {
	memset(env, 0, sizeof(*env));
	env->display = wl_display_create();
	assert(env->display != NULL);
	env->loop = wl_display_get_event_loop(env->display);
	const uint32_t shm_formats[] = {
		DRM_FORMAT_ARGB8888,
		DRM_FORMAT_XRGB8888,
	};
	assert(wlr_shm_create(env->display, 1, shm_formats, 2) != NULL);

	env->manager = wlr_screencopy_manager_v1_create(env->display);
	assert(env->manager != NULL);

	wlr_allocator_init(&env->allocator, &test_allocator_impl,
		WLR_BUFFER_CAP_DATA_PTR);
	wlr_renderer_init(&env->renderer.base, &test_renderer_impl,
		WLR_BUFFER_CAP_DATA_PTR);

	wlr_output_init(&env->output, NULL, &test_output_impl, env->loop, NULL);
	env->output.enabled = true;
	env->output.renderer = &env->renderer.base;
	env->output.allocator = &env->allocator;
	env->output.render_format = DRM_FORMAT_XRGB8888;
	env_set_output_config(env, width, height, scale, transform);
	wlr_output_create_global(&env->output, env->display);

	int sv[2];
	assert(socketpair(AF_UNIX, SOCK_STREAM, 0, sv) == 0);
	env->client = wl_client_create(env->display, sv[0]);
	assert(env->client != NULL);
	env->client_fd = sv[1];
	env->next_id = 2;

	// Request registry
	env->registry_id = env->next_id++;
	uint32_t get_reg[3] = {
		WL_DISPLAY_ID,
		(12u << 16) | WL_DISPLAY_GET_REGISTRY,
		env->registry_id,
	};
	send_msg(env->client_fd, get_reg, 3, -1);
	dispatch_and_flush(env);

	// Parse globals
	uint8_t buf[8192];
	size_t len = read_all_events(env->client_fd, buf, sizeof(buf));
	size_t off = 0;
	while (off + 8 <= len) {
		uint32_t obj_id, size_op;
		memcpy(&obj_id, buf + off, 4);
		memcpy(&size_op, buf + off + 4, 4);
		uint32_t size = size_op >> 16;
		uint32_t opcode = size_op & 0xffff;
		assert(size >= 8 && off + size <= len);

		if (obj_id == env->registry_id && opcode == WL_REGISTRY_GLOBAL_EVENT) {
			uint32_t name, str_len;
			memcpy(&name, buf + off + 8, 4);
			memcpy(&str_len, buf + off + 12, 4);
			const char *iface = (const char *)(buf + off + 16);
			if (strcmp(iface, "wl_output") == 0) {
				env->output_global = name;
			} else if (strcmp(iface, "zwlr_screencopy_manager_v1") == 0) {
				env->mgr_global = name;
			} else if (strcmp(iface, "wl_shm") == 0) {
				env->shm_global = name;
			}
		}
		off += size;
	}

	assert(env->output_global != 0);
	assert(env->mgr_global != 0);
	assert(env->shm_global != 0);

	env->output_id = env->next_id++;
	send_registry_bind(env->client_fd, env->registry_id, env->output_global,
		"wl_output", 1, env->output_id);

	env->mgr_id = env->next_id++;
	send_registry_bind(env->client_fd, env->registry_id, env->mgr_global,
		"zwlr_screencopy_manager_v1", 3, env->mgr_id);

	env->shm_id = env->next_id++;
	send_registry_bind(env->client_fd, env->registry_id, env->shm_global,
		"wl_shm", 1, env->shm_id);

	dispatch_and_flush(env);
	// Drain wl_output/wl_shm initial events
	read_all_events(env->client_fd, buf, sizeof(buf));
}

static void env_finish(struct test_env *env) {
	close(env->client_fd);
	wl_client_destroy(env->client);
	wlr_swapchain_destroy(env->output.swapchain);
	env->output.swapchain = NULL;
	wlr_output_destroy(&env->output);
	wl_display_destroy(env->display);
}

static uint32_t create_shm_buffer(struct test_env *env, uint32_t width,
		uint32_t height, uint32_t stride, uint32_t format) {
	size_t size = (size_t)stride * (size_t)height;
	char tmpl[] = "/tmp/wlr-screencopy-test-XXXXXX";
	int fd = mkstemp(tmpl);
	assert(fd >= 0);
	unlink(tmpl);
	assert(ftruncate(fd, (off_t)size) == 0);

	uint32_t pool_id = env->next_id++;
	uint32_t create_pool[4] = {
		env->shm_id,
		(16u << 16) | WL_SHM_CREATE_POOL,
		pool_id,
		(uint32_t)size,
	};
	send_msg(env->client_fd, create_pool, 4, fd);
	close(fd);

	uint32_t buf_id = env->next_id++;
	uint32_t create_buf[8] = {
		pool_id,
		(32u << 16) | WL_SHM_POOL_CREATE_BUFFER,
		buf_id,
		0, // offset
		width,
		height,
		stride,
		format,
	};
	send_msg(env->client_fd, create_buf, 8, -1);

	uint32_t destroy_pool[2] = {
		pool_id,
		(8u << 16) | WL_SHM_POOL_DESTROY,
	};
	send_msg(env->client_fd, destroy_pool, 2, -1);

	dispatch_and_flush(env);
	return buf_id;
}

static void destroy_buffer_id(struct test_env *env, uint32_t buf_id) {
	uint32_t destroy_buf[2] = {
		buf_id,
		(8u << 16) | WL_BUFFER_DESTROY,
	};
	send_msg(env->client_fd, destroy_buf, 2, -1);
}

static void destroy_frame_id(struct test_env *env, uint32_t frame_id) {
	uint32_t destroy_frame[2] = {
		frame_id,
		(8u << 16) | SCREENCOPY_FRAME_DESTROY,
	};
	send_msg(env->client_fd, destroy_frame, 2, -1);
}

static uint32_t request_capture_region(struct test_env *env,
		int32_t x, int32_t y, int32_t width, int32_t height,
		struct frame_events *ev) {
	memset(ev, 0, sizeof(*ev));
	uint32_t frame_id = env->next_id++;
	uint32_t req[9] = {
		env->mgr_id,
		(36u << 16) | SCREENCOPY_MGR_CAPTURE_OUTPUT_REGION,
		frame_id,
		0, // overlay_cursor
		env->output_id,
		(uint32_t)x,
		(uint32_t)y,
		(uint32_t)width,
		(uint32_t)height,
	};
	send_msg(env->client_fd, req, 9, -1);
	dispatch_and_flush(env);

	uint8_t buf[4096];
	size_t len = read_all_events(env->client_fd, buf, sizeof(buf));
	parse_frame_events(buf, len, frame_id, ev);
	return frame_id;
}

static uint32_t request_capture_output(struct test_env *env,
		struct frame_events *ev) {
	memset(ev, 0, sizeof(*ev));
	uint32_t frame_id = env->next_id++;
	uint32_t req[5] = {
		env->mgr_id,
		(20u << 16) | SCREENCOPY_MGR_CAPTURE_OUTPUT,
		frame_id,
		0, // overlay_cursor
		env->output_id,
	};
	send_msg(env->client_fd, req, 5, -1);
	dispatch_and_flush(env);

	uint8_t buf[4096];
	size_t len = read_all_events(env->client_fd, buf, sizeof(buf));
	parse_frame_events(buf, len, frame_id, ev);
	return frame_id;
}

static void send_copy_and_commit(struct test_env *env, uint32_t frame_id,
		uint32_t buf_id, int commit_width, int commit_height,
		struct frame_events *ev) {
	memset(ev, 0, sizeof(*ev));
	uint32_t req[3] = {
		frame_id,
		(12u << 16) | SCREENCOPY_FRAME_COPY,
		buf_id,
	};
	send_msg(env->client_fd, req, 3, -1);
	dispatch_and_flush(env);

	struct wlr_buffer *src_buffer = test_buffer_create(commit_width, commit_height);
	struct wlr_output_state state;
	wlr_output_state_init(&state);
	wlr_output_state_set_buffer(&state, src_buffer);
	struct wlr_output_event_commit commit_event = {
		.output = &env->output,
		.when = { .tv_sec = 1, .tv_nsec = 2 },
		.state = &state,
	};
	wl_signal_emit_mutable(&env->output.events.commit, &commit_event);
	wlr_output_state_finish(&state);
	wlr_buffer_drop(src_buffer);

	wl_display_flush_clients(env->display);
	uint8_t buf[4096];
	size_t len = read_all_events(env->client_fd, buf, sizeof(buf));
	parse_frame_events(buf, len, frame_id, ev);
}

static void assert_region_fails(struct test_env *env,
		int32_t x, int32_t y, int32_t w, int32_t h) {
	int prev_calls = env->renderer.read_pixels_calls;
	struct frame_events ev;
	uint32_t frame_id = request_capture_region(env, x, y, w, h, &ev);
	assert(ev.got_failed);
	assert(!ev.got_buffer);
	assert(!ev.got_ready);
	assert(env->renderer.read_pixels_calls == prev_calls);
	destroy_frame_id(env, frame_id);
	dispatch_and_flush(env);
}

static void test_overflow_and_invalid_regions(void) {
	struct test_env env;
	env_init(&env, 1920, 1080, 1.0f, WL_OUTPUT_TRANSFORM_NORMAL);

	// Signed 32-bit x + width overflow (0x7fffff80 + 128 == INT32_MIN)
	assert_region_fails(&env, 0x7fffff80, 0, 128, 32);
	// Signed 32-bit y + height overflow
	assert_region_fails(&env, 0, 0x7fffff80, 32, 128);
	// INT32_MAX coordinates / dimensions
	assert_region_fails(&env, INT32_MAX, 0, 1, 1);
	assert_region_fails(&env, 0, INT32_MAX, 1, 1);
	assert_region_fails(&env, 1920, 0, 100, 100);
	assert_region_fails(&env, 0, 1080, 100, 100);
	// Negative / zero dimensions
	assert_region_fails(&env, 0, 0, 0, 32);
	assert_region_fails(&env, 0, 0, 32, 0);
	assert_region_fails(&env, 0, 0, -10, 32);
	assert_region_fails(&env, 0, 0, 32, -10);
	assert_region_fails(&env, 0, 0, INT32_MIN, 32);
	// Entirely negative region
	assert_region_fails(&env, -100, -100, 50, 50);
	assert_region_fails(&env, INT32_MIN, 0, INT32_MAX, 32);

	assert(env.renderer.read_pixels_calls == 0);
	env_finish(&env);
}

static void test_valid_and_clipped_regions(void) {
	struct test_env env;
	env_init(&env, 1920, 1080, 1.0f, WL_OUTPUT_TRANSFORM_NORMAL);

	// Full output capture
	struct frame_events ev;
	uint32_t frame_id = request_capture_output(&env, &ev);
	assert(!ev.got_failed && ev.got_buffer && ev.got_buffer_done);
	assert(ev.buffer_width == 1920 && ev.buffer_height == 1080);

	uint32_t buf_id = create_shm_buffer(&env, ev.buffer_width, ev.buffer_height,
		ev.buffer_stride, ev.buffer_format);
	send_copy_and_commit(&env, frame_id, buf_id, 1920, 1080, &ev);
	assert(ev.got_flags && ev.got_ready && !ev.got_failed);
	assert(env.renderer.read_pixels_calls == 1);
	assert(env.renderer.last_src_box.x == 0 && env.renderer.last_src_box.y == 0);
	assert(env.renderer.last_src_box.width == 1920 && env.renderer.last_src_box.height == 1080);
	destroy_frame_id(&env, frame_id);
	destroy_buffer_id(&env, buf_id);
	dispatch_and_flush(&env);

	// In-bounds region capture
	frame_id = request_capture_region(&env, 100, 200, 300, 400, &ev);
	assert(!ev.got_failed && ev.got_buffer && ev.got_buffer_done);
	assert(ev.buffer_width == 300 && ev.buffer_height == 400);

	buf_id = create_shm_buffer(&env, ev.buffer_width, ev.buffer_height,
		ev.buffer_stride, ev.buffer_format);
	send_copy_and_commit(&env, frame_id, buf_id, 1920, 1080, &ev);
	assert(ev.got_flags && ev.got_ready && !ev.got_failed);
	assert(env.renderer.read_pixels_calls == 2);
	assert(env.renderer.last_src_box.x == 100 && env.renderer.last_src_box.y == 200);
	assert(env.renderer.last_src_box.width == 300 && env.renderer.last_src_box.height == 400);
	destroy_frame_id(&env, frame_id);
	destroy_buffer_id(&env, buf_id);
	dispatch_and_flush(&env);

	// Partially out-of-bounds (top-left overhang) is clipped to output extents
	frame_id = request_capture_region(&env, -10, -20, 50, 60, &ev);
	assert(!ev.got_failed && ev.got_buffer && ev.got_buffer_done);
	assert(ev.buffer_width == 40 && ev.buffer_height == 40);

	buf_id = create_shm_buffer(&env, ev.buffer_width, ev.buffer_height,
		ev.buffer_stride, ev.buffer_format);
	send_copy_and_commit(&env, frame_id, buf_id, 1920, 1080, &ev);
	assert(ev.got_flags && ev.got_ready && !ev.got_failed);
	assert(env.renderer.read_pixels_calls == 3);
	assert(env.renderer.last_src_box.x == 0 && env.renderer.last_src_box.y == 0);
	assert(env.renderer.last_src_box.width == 40 && env.renderer.last_src_box.height == 40);
	destroy_frame_id(&env, frame_id);
	destroy_buffer_id(&env, buf_id);
	dispatch_and_flush(&env);

	// Partially out-of-bounds with huge width (overflow-safe clipping)
	frame_id = request_capture_region(&env, 1900, 1000, INT32_MAX, INT32_MAX, &ev);
	assert(!ev.got_failed && ev.got_buffer && ev.got_buffer_done);
	assert(ev.buffer_width == 20 && ev.buffer_height == 80);

	buf_id = create_shm_buffer(&env, ev.buffer_width, ev.buffer_height,
		ev.buffer_stride, ev.buffer_format);
	send_copy_and_commit(&env, frame_id, buf_id, 1920, 1080, &ev);
	assert(ev.got_flags && ev.got_ready && !ev.got_failed);
	assert(env.renderer.read_pixels_calls == 4);
	assert(env.renderer.last_src_box.x == 1900 && env.renderer.last_src_box.y == 1000);
	assert(env.renderer.last_src_box.width == 20 && env.renderer.last_src_box.height == 80);
	destroy_frame_id(&env, frame_id);
	destroy_buffer_id(&env, buf_id);
	dispatch_and_flush(&env);

	env_finish(&env);
}

static void test_scaled_and_rotated_outputs(void) {
	struct test_env env;
	// 1920x1080 rotated 90 degrees with scale 2.0 -> logical 540x960
	env_init(&env, 1920, 1080, 2.0f, WL_OUTPUT_TRANSFORM_90);

	// Overflowing coordinates on scaled/rotated output must fail without UB
	assert_region_fails(&env, 0x7fffff80, 0, 128, 32);
	assert_region_fails(&env, 0, 0x7fffff80, 32, 128);
	assert_region_fails(&env, 540, 0, 10, 10);
	assert_region_fails(&env, 0, 960, 10, 10);

	// Valid region on scaled/rotated output
	struct frame_events ev;
	uint32_t frame_id = request_capture_region(&env, 10, 20, 100, 50, &ev);
	assert(!ev.got_failed && ev.got_buffer && ev.got_buffer_done);
	// Inverted transform (270): x'=y=20, y'=ow-x-w=540-10-100=430, w'=50, h'=100
	// Scaled by 2.0: (40, 860, 100, 200)
	assert(ev.buffer_width == 100 && ev.buffer_height == 200);

	uint32_t buf_id = create_shm_buffer(&env, ev.buffer_width, ev.buffer_height,
		ev.buffer_stride, ev.buffer_format);
	send_copy_and_commit(&env, frame_id, buf_id, 1920, 1080, &ev);
	assert(ev.got_flags && ev.got_ready && !ev.got_failed);
	assert(env.renderer.read_pixels_calls == 1);
	assert(env.renderer.last_src_box.x == 40 && env.renderer.last_src_box.y == 860);
	assert(env.renderer.last_src_box.width == 100 && env.renderer.last_src_box.height == 200);
	destroy_frame_id(&env, frame_id);
	destroy_buffer_id(&env, buf_id);
	dispatch_and_flush(&env);

	// Fractional scale 1.5 with transform 270 and oversized region clipped to full output
	env_set_output_config(&env, 1920, 1080, 1.5f, WL_OUTPUT_TRANSFORM_270);
	frame_id = request_capture_region(&env, -50, -50, 5000, 5000, &ev);
	assert(!ev.got_failed && ev.got_buffer && ev.got_buffer_done);
	assert(ev.buffer_width == 1920 && ev.buffer_height == 1080);

	buf_id = create_shm_buffer(&env, ev.buffer_width, ev.buffer_height,
		ev.buffer_stride, ev.buffer_format);
	send_copy_and_commit(&env, frame_id, buf_id, 1920, 1080, &ev);
	assert(ev.got_flags && ev.got_ready && !ev.got_failed);
	assert(env.renderer.read_pixels_calls == 2);
	assert(env.renderer.last_src_box.x == 0 && env.renderer.last_src_box.y == 0);
	assert(env.renderer.last_src_box.width == 1920 && env.renderer.last_src_box.height == 1080);
	destroy_frame_id(&env, frame_id);
	destroy_buffer_id(&env, buf_id);
	dispatch_and_flush(&env);

	// Sub-1.0 scale where a 1x1 logical box rounds down to 0x0 buffer pixels must fail
	env_set_output_config(&env, 100, 100, 0.5f, WL_OUTPUT_TRANSFORM_NORMAL);
	assert_region_fails(&env, 0, 0, 1, 1);

	env_finish(&env);
}

static void test_commit_resize_and_overflow_guard(void) {
	struct test_env env;
	env_init(&env, 1920, 1080, 1.0f, WL_OUTPUT_TRANSFORM_NORMAL);

	// Output shrinks between capture_output and commit -> must fail cleanly
	struct frame_events ev;
	uint32_t frame_id = request_capture_region(&env, 100, 100, 200, 200, &ev);
	assert(!ev.got_failed && ev.got_buffer);
	uint32_t buf_id = create_shm_buffer(&env, ev.buffer_width, ev.buffer_height,
		ev.buffer_stride, ev.buffer_format);
	send_copy_and_commit(&env, frame_id, buf_id, 250, 250, &ev);
	assert(ev.got_failed && !ev.got_ready);
	assert(env.renderer.read_pixels_calls == 0);
	destroy_frame_id(&env, frame_id);
	destroy_buffer_id(&env, buf_id);
	dispatch_and_flush(&env);

	// Directly exercise frame_handle_output_commit overflow-safe bounds check
	// for x + width overflow
	frame_id = request_capture_region(&env, 0, 0, 128, 32, &ev);
	assert(!ev.got_failed && ev.got_buffer);
	buf_id = create_shm_buffer(&env, ev.buffer_width, ev.buffer_height,
		ev.buffer_stride, ev.buffer_format);

	uint32_t copy_req[3] = {
		frame_id,
		(12u << 16) | SCREENCOPY_FRAME_COPY,
		buf_id,
	};
	send_msg(env.client_fd, copy_req, 3, -1);
	dispatch_and_flush(&env);

	assert(!wl_list_empty(&env.manager->frames));
	struct wlr_screencopy_frame_v1 *frame =
		wl_container_of(env.manager->frames.next, frame, link);
	frame->box.x = 0x7fffff80;
	frame->box.width = 128;

	struct wlr_buffer *src_buffer = test_buffer_create(1920, 1080);
	struct wlr_output_state state;
	wlr_output_state_init(&state);
	wlr_output_state_set_buffer(&state, src_buffer);
	struct wlr_output_event_commit commit_event = {
		.output = &env.output,
		.when = { .tv_sec = 1, .tv_nsec = 2 },
		.state = &state,
	};
	wl_signal_emit_mutable(&env.output.events.commit, &commit_event);
	wlr_output_state_finish(&state);
	wlr_buffer_drop(src_buffer);
	wl_display_flush_clients(env.display);

	uint8_t buf[4096];
	size_t len = read_all_events(env.client_fd, buf, sizeof(buf));
	memset(&ev, 0, sizeof(ev));
	parse_frame_events(buf, len, frame_id, &ev);
	assert(ev.got_failed && !ev.got_ready);
	assert(env.renderer.read_pixels_calls == 0);
	destroy_frame_id(&env, frame_id);
	destroy_buffer_id(&env, buf_id);
	dispatch_and_flush(&env);

	// Same direct check for y + height overflow
	frame_id = request_capture_region(&env, 0, 0, 32, 128, &ev);
	assert(!ev.got_failed && ev.got_buffer);
	buf_id = create_shm_buffer(&env, ev.buffer_width, ev.buffer_height,
		ev.buffer_stride, ev.buffer_format);
	copy_req[0] = frame_id;
	copy_req[2] = buf_id;
	send_msg(env.client_fd, copy_req, 3, -1);
	dispatch_and_flush(&env);

	assert(!wl_list_empty(&env.manager->frames));
	frame = wl_container_of(env.manager->frames.next, frame, link);
	frame->box.y = 0x7fffff80;
	frame->box.height = 128;

	src_buffer = test_buffer_create(1920, 1080);
	wlr_output_state_init(&state);
	wlr_output_state_set_buffer(&state, src_buffer);
	commit_event.state = &state;
	wl_signal_emit_mutable(&env.output.events.commit, &commit_event);
	wlr_output_state_finish(&state);
	wlr_buffer_drop(src_buffer);
	wl_display_flush_clients(env.display);

	len = read_all_events(env.client_fd, buf, sizeof(buf));
	memset(&ev, 0, sizeof(ev));
	parse_frame_events(buf, len, frame_id, &ev);
	assert(ev.got_failed && !ev.got_ready);
	assert(env.renderer.read_pixels_calls == 0);
	destroy_frame_id(&env, frame_id);
	destroy_buffer_id(&env, buf_id);
	dispatch_and_flush(&env);

	env_finish(&env);
}

int main(void) {
	test_overflow_and_invalid_regions();
	test_valid_and_clipped_regions();
	test_scaled_and_rotated_outputs();
	test_commit_resize_and_overflow_guard();
	return 0;
}
