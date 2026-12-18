#include <assert.h>
#include <drm_fourcc.h>
#include <stdbool.h>
#include <stdlib.h>
#include <wayland-server-core.h>
#include <wlr/backend/headless.h>
#include <wlr/interfaces/wlr_buffer.h>
#include <wlr/kfx/kfx.h>
#include <wlr/render/allocator.h>
#include <wlr/render/color.h>
#include <wlr/render/pixman.h>
#include <wlr/types/wlr_output.h>
#include <wlr/types/wlr_scene.h>

#include "types/wlr_scene.h"

struct test_shm_buffer {
	struct wlr_buffer base;
	uint32_t format;
	uint32_t *data;
};

static void test_shm_buffer_destroy(struct wlr_buffer *wlr_buffer) {
	struct test_shm_buffer *buf = wl_container_of(wlr_buffer, buf, base);
	free(buf->data);
	free(buf);
}

static bool test_shm_buffer_begin_data_ptr_access(struct wlr_buffer *wlr_buffer,
		uint32_t flags, void **data, uint32_t *format, size_t *stride) {
	struct test_shm_buffer *buf = wl_container_of(wlr_buffer, buf, base);
	*data = buf->data;
	*format = buf->format;
	*stride = (size_t)wlr_buffer->width * 4;
	return true;
}

static void test_shm_buffer_end_data_ptr_access(struct wlr_buffer *wlr_buffer) {
	(void)wlr_buffer;
}

static const struct wlr_buffer_impl test_shm_buffer_impl = {
	.destroy = test_shm_buffer_destroy,
	.begin_data_ptr_access = test_shm_buffer_begin_data_ptr_access,
	.end_data_ptr_access = test_shm_buffer_end_data_ptr_access,
};

static struct wlr_buffer *create_test_buffer(int width, int height, uint32_t format) {
	struct test_shm_buffer *buf = calloc(1, sizeof(*buf));
	assert(buf != NULL);
	buf->format = format;
	buf->data = calloc((size_t)width * (size_t)height, sizeof(uint32_t));
	assert(buf->data != NULL);
	wlr_buffer_init(&buf->base, &test_shm_buffer_impl, width, height);
	return &buf->base;
}

static void dummy_hook_render(struct wlr_kfx_node_hook *hook,
		enum wlr_kfx_hook_stage stage, const struct wlr_kfx_render_ctx *ctx) {
	(void)hook;
	(void)stage;
	(void)ctx;
}

static const struct wlr_kfx_node_hook_impl dummy_hook_impl = {
	.render = dummy_hook_render,
};

static void test_kfx_output_predicates(struct wlr_output *output) {
	const struct wlr_output_image_description sdr_desc = {
		.primaries = WLR_COLOR_NAMED_PRIMARIES_SRGB,
		.transfer_function = WLR_COLOR_TRANSFER_FUNCTION_GAMMA22,
	};
	const struct wlr_output_image_description pq_no_peak = {
		.primaries = WLR_COLOR_NAMED_PRIMARIES_BT2020,
		.transfer_function = WLR_COLOR_TRANSFER_FUNCTION_ST2084_PQ,
	};
	const struct wlr_output_image_description pq_600 = {
		.primaries = WLR_COLOR_NAMED_PRIMARIES_BT2020,
		.transfer_function = WLR_COLOR_TRANSFER_FUNCTION_ST2084_PQ,
		.mastering_luminance = { .min = 0.001, .max = 600.0 },
		.max_cll = 600,
	};

	// Clean state
	assert(!kfx_output_blocks_direct_scanout(output, NULL));
	assert(!kfx_output_requires_two_pass(output, NULL));
	assert(!kfx_output_blocks_direct_scanout(output, &pq_600));
	assert(!kfx_output_requires_two_pass(output, &pq_600));

	// Default Kajo SDR flags: dither=true, tonemap=true
	wlr_kfx_output_set_dither(output, true);
	wlr_kfx_output_set_tonemap(output, true, 400.0f);
	assert(!kfx_output_blocks_direct_scanout(output, NULL));
	assert(!kfx_output_blocks_direct_scanout(output, &sdr_desc));
	assert(kfx_output_requires_two_pass(output, NULL));
	assert(kfx_output_requires_two_pass(output, &sdr_desc));
	assert(!kfx_output_get_tonemap_params(output, NULL, NULL, NULL));
	assert(!kfx_output_get_tonemap_params(output, &sdr_desc, NULL, NULL));

	// SDR with dither=false and tonemap=true (even with peak, sdr_white, brightness):
	// never triggers two-pass or blocks scanout on SDR outputs.
	wlr_kfx_output_set_dither(output, false);
	wlr_kfx_output_set_sdr_white_nits(output, 250.0f);
	wlr_kfx_output_set_brightness(output, 0.5f);
	assert(!kfx_output_blocks_direct_scanout(output, NULL));
	assert(!kfx_output_blocks_direct_scanout(output, &sdr_desc));
	assert(!kfx_output_requires_two_pass(output, NULL));
	assert(!kfx_output_requires_two_pass(output, &sdr_desc));

	// On PQ outputs, active tonemap and brightness < 1.0 block scanout and require two-pass
	assert(kfx_output_get_tonemap_params(output, &pq_600, NULL, NULL));
	assert(kfx_output_blocks_direct_scanout(output, &pq_600));
	assert(kfx_output_requires_two_pass(output, &pq_600));

	// PQ with dither=true, sdr_white=203, brightness=1.0, tonemap=false:
	// does NOT block direct scanout for matching PQ buffers, but DOES require two-pass when compositing
	wlr_kfx_output_set_dither(output, true);
	wlr_kfx_output_set_tonemap(output, false, 0.0f);
	wlr_kfx_output_set_sdr_white_nits(output, 203.0f);
	wlr_kfx_output_set_brightness(output, 1.0f);
	assert(!kfx_output_blocks_direct_scanout(output, &pq_600));
	assert(kfx_output_requires_two_pass(output, &pq_600));

	// PQ with tonemap=true but no peak metadata (inactive tonemap): does not block scanout
	wlr_kfx_output_set_dither(output, false);
	wlr_kfx_output_set_tonemap(output, true, 0.0f);
	assert(!kfx_output_get_tonemap_params(output, &pq_no_peak, NULL, NULL));
	assert(!kfx_output_blocks_direct_scanout(output, &pq_no_peak));
	// sdr_white_nits=203 still requires two-pass for composited PQ frames
	assert(kfx_output_requires_two_pass(output, &pq_no_peak));
	// With peak metadata (pq_600), tonemap IS active -> blocks scanout
	assert(kfx_output_get_tonemap_params(output, &pq_600, NULL, NULL));
	assert(kfx_output_blocks_direct_scanout(output, &pq_600));

	// PQ with brightness < 1.0 and tonemap=false -> blocks scanout
	wlr_kfx_output_set_tonemap(output, false, 0.0f);
	wlr_kfx_output_set_brightness(output, 0.7f);
	assert(kfx_output_blocks_direct_scanout(output, &pq_no_peak));
	assert(kfx_output_requires_two_pass(output, &pq_no_peak));

	// Explicit require_two_pass blocks scanout even on SDR
	wlr_kfx_output_set_brightness(output, 1.0f);
	wlr_kfx_output_set_sdr_white_nits(output, 0.0f);
	wlr_kfx_output_set_two_pass(output, true);
	assert(kfx_output_blocks_direct_scanout(output, NULL));
	assert(kfx_output_requires_two_pass(output, NULL));

	// Reset all flags
	wlr_kfx_output_set_two_pass(output, false);
	assert(!kfx_output_blocks_direct_scanout(output, NULL));
	assert(!kfx_output_requires_two_pass(output, NULL));
}

static void test_scene_direct_scanout_gating(void) {
	struct wl_display *display = wl_display_create();
	assert(display != NULL);
	struct wl_event_loop *loop = wl_display_get_event_loop(display);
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

	test_kfx_output_predicates(output);

	struct wlr_scene *scene = wlr_scene_create();
	assert(scene != NULL);
	struct wlr_scene_output *scene_output = wlr_scene_output_create(scene, output);
	assert(scene_output != NULL);

	struct wlr_buffer *client_buf = create_test_buffer(64, 64, DRM_FORMAT_XRGB8888);
	struct wlr_scene_buffer *scene_buf = wlr_scene_buffer_create(&scene->tree, client_buf);
	assert(scene_buf != NULL);
	wlr_scene_buffer_set_dest_size(scene_buf, 64, 64);

	// 1. SDR output with default KFX flags (dither=true, tonemap=true) -> direct scanout succeeds
	wlr_kfx_output_set_dither(output, true);
	wlr_kfx_output_set_tonemap(output, true, 400.0f);
	wlr_kfx_output_set_sdr_white_nits(output, 250.0f);
	wlr_kfx_output_set_brightness(output, 0.5f);

	wlr_output_state_init(&state);
	assert(wlr_scene_output_build_state(scene_output, &state, NULL));
	assert(state.buffer == client_buf);
	wlr_output_state_finish(&state);

	// 2. Explicit require_two_pass blocks direct scanout
	wlr_kfx_output_set_two_pass(output, true);
	wlr_output_state_init(&state);
	assert(wlr_scene_output_build_state(scene_output, &state, NULL));
	assert(state.buffer != NULL && state.buffer != client_buf);
	wlr_output_state_finish(&state);
	wlr_kfx_output_set_two_pass(output, false);

	// 3. Attaching a node KFX hook blocks direct scanout
	struct wlr_kfx_node_hook hook = {0};
	assert(wlr_kfx_node_hook_init(&hook, &scene_buf->node, WLR_KFX_AFTER, &dummy_hook_impl));
	wlr_output_state_init(&state);
	assert(wlr_scene_output_build_state(scene_output, &state, NULL));
	assert(state.buffer != NULL && state.buffer != client_buf);
	wlr_output_state_finish(&state);
	wlr_kfx_node_hook_finish(&hook);

	// 4. Supplying a color_transform (e.g. night-light) blocks direct scanout
	float matrix[9] = {
		1.0f, 0.0f, 0.0f,
		0.0f, 0.9f, 0.0f,
		0.0f, 0.0f, 0.8f,
	};
	struct wlr_color_transform *ct = wlr_color_transform_init_matrix(matrix);
	assert(ct != NULL);
	wlr_output_state_init(&state);
	assert(wlr_scene_output_build_state(scene_output, &state,
		&(struct wlr_scene_output_state_options){
			.color_transform = ct,
		}));
	assert(state.buffer != NULL && state.buffer != client_buf);
	wlr_output_state_finish(&state);
	wlr_color_transform_unref(ct);

	// 5. HDR10 PQ output with matching PQ BT.2020 fullscreen buffer
	const struct wlr_output_image_description pq_600 = {
		.primaries = WLR_COLOR_NAMED_PRIMARIES_BT2020,
		.transfer_function = WLR_COLOR_TRANSFER_FUNCTION_ST2084_PQ,
		.mastering_luminance = { .min = 0.001, .max = 600.0 },
		.max_cll = 600,
	};
	const struct wlr_output_image_description *orig_img_desc = output->image_description;
	output->image_description = &pq_600;
	wlr_scene_buffer_set_transfer_function(scene_buf, WLR_COLOR_TRANSFER_FUNCTION_ST2084_PQ);
	wlr_scene_buffer_set_primaries(scene_buf, WLR_COLOR_NAMED_PRIMARIES_BT2020);

	// 5a. PQ with dither=true, sdr_white=203, brightness=1.0, tonemap=false -> direct scanout succeeds
	wlr_kfx_output_set_dither(output, true);
	wlr_kfx_output_set_sdr_white_nits(output, 203.0f);
	wlr_kfx_output_set_brightness(output, 1.0f);
	wlr_kfx_output_set_tonemap(output, false, 0.0f);
	wlr_output_state_init(&state);
	assert(wlr_scene_output_build_state(scene_output, &state, NULL));
	assert(state.buffer == client_buf);
	wlr_output_state_finish(&state);

	// 5b. PQ with active tonemap -> direct scanout blocked
	wlr_kfx_output_set_tonemap(output, true, 0.0f);
	wlr_output_state_init(&state);
	assert(wlr_scene_output_build_state(scene_output, &state, NULL));
	assert(state.buffer != NULL && state.buffer != client_buf);
	wlr_output_state_finish(&state);

	// 5c. PQ with tonemap=false, brightness=0.5 -> direct scanout blocked
	wlr_kfx_output_set_tonemap(output, false, 0.0f);
	wlr_kfx_output_set_brightness(output, 0.5f);
	wlr_output_state_init(&state);
	assert(wlr_scene_output_build_state(scene_output, &state, NULL));
	assert(state.buffer != NULL && state.buffer != client_buf);
	wlr_output_state_finish(&state);

	// 5d. SDR buffer on PQ output -> color_management_is_scanout_allowed rejects scanout
	wlr_kfx_output_set_brightness(output, 1.0f);
	wlr_scene_buffer_set_transfer_function(scene_buf, WLR_COLOR_TRANSFER_FUNCTION_GAMMA22);
	wlr_scene_buffer_set_primaries(scene_buf, WLR_COLOR_NAMED_PRIMARIES_SRGB);
	wlr_output_state_init(&state);
	assert(wlr_scene_output_build_state(scene_output, &state, NULL));
	assert(state.buffer != NULL && state.buffer != client_buf);
	wlr_output_state_finish(&state);

	output->image_description = orig_img_desc;

	wlr_buffer_drop(client_buf);
	wlr_scene_output_destroy(scene_output);
	wlr_scene_node_destroy(&scene->tree.node);
	wlr_output_destroy(output);
	wlr_allocator_destroy(allocator);
	wlr_renderer_destroy(renderer);
	wlr_backend_destroy(backend);
	wl_display_destroy(display);
}

int main(void) {
	test_scene_direct_scanout_gating();
	return 0;
}
