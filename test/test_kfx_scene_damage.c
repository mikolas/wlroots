#define _POSIX_C_SOURCE 200809L
#include <assert.h>
#include <drm_fourcc.h>
#include <stdlib.h>
#include <string.h>
#include <wayland-server-core.h>
#include <wlr/backend/headless.h>
#include <wlr/interfaces/wlr_buffer.h>
#include <wlr/kfx/scene.h>
#include <wlr/render/allocator.h>
#include <wlr/render/wlr_renderer.h>
#include <wlr/types/wlr_output.h>
#include <wlr/types/wlr_scene.h>

struct dummy_shm_buffer {
	struct wlr_buffer base;
	uint32_t *data;
	int stride;
};

static void dummy_buffer_destroy(struct wlr_buffer *wlr_buffer) {
	struct dummy_shm_buffer *buf = wl_container_of(wlr_buffer, buf, base);
	free(buf->data);
	free(buf);
}

static bool dummy_buffer_begin_data_ptr_access(struct wlr_buffer *wlr_buffer,
		uint32_t flags, void **data, uint32_t *format, size_t *stride) {
	struct dummy_shm_buffer *buf = wl_container_of(wlr_buffer, buf, base);
	*data = buf->data;
	*format = DRM_FORMAT_ARGB8888;
	*stride = (size_t)buf->stride;
	return true;
}

static void dummy_buffer_end_data_ptr_access(struct wlr_buffer *wlr_buffer) {
	(void)wlr_buffer;
}

static const struct wlr_buffer_impl dummy_buffer_impl = {
	.destroy = dummy_buffer_destroy,
	.begin_data_ptr_access = dummy_buffer_begin_data_ptr_access,
	.end_data_ptr_access = dummy_buffer_end_data_ptr_access,
};

static struct wlr_buffer *create_dummy_buffer(int width, int height) {
	struct dummy_shm_buffer *buf = calloc(1, sizeof(*buf));
	assert(buf != NULL);
	buf->stride = width * 4;
	buf->data = calloc((size_t)height, (size_t)buf->stride);
	assert(buf->data != NULL);
	wlr_buffer_init(&buf->base, &dummy_buffer_impl, width, height);
	return &buf->base;
}

int main(void) {
	setenv("WLR_BACKENDS", "headless", 1);
	setenv("WLR_RENDERER", "pixman", 1);

	struct wl_display *dpy = wl_display_create();
	assert(dpy != NULL);
	struct wl_event_loop *loop = wl_display_get_event_loop(dpy);
	struct wlr_backend *backend = wlr_headless_backend_create(loop);
	assert(backend != NULL);
	struct wlr_renderer *renderer = wlr_renderer_autocreate(backend);
	assert(renderer != NULL);
	struct wlr_allocator *alloc = wlr_allocator_autocreate(backend, renderer);
	assert(alloc != NULL);

	struct wlr_output *wo = wlr_headless_add_output(backend, 1280, 720);
	assert(wo != NULL);
	assert(wlr_output_init_render(wo, alloc, renderer));
	struct wlr_output_state ost;
	wlr_output_state_init(&ost);
	wlr_output_state_set_enabled(&ost, true);
	wlr_output_state_set_custom_mode(&ost, 1280, 720, 0);
	assert(wlr_output_commit_state(wo, &ost));
	wlr_output_state_finish(&ost);
	assert(wlr_backend_start(backend));

	struct wlr_scene *scene = wlr_scene_create();
	assert(scene != NULL);
	struct wlr_scene_output *so = wlr_scene_output_create(scene, wo);
	assert(so != NULL);

	/* Background and below node */
	const float bg_col[4] = { 0.1f, 0.2f, 0.3f, 1.0f };
	struct wlr_scene_rect *bg = wlr_scene_rect_create(&scene->tree, 1280, 720, bg_col);
	assert(bg != NULL);

	const float under_col[4] = { 0.2f, 0.7f, 0.2f, 1.0f };
	struct wlr_scene_rect *under = wlr_scene_rect_create(&scene->tree, 120, 120, under_col);
	assert(under != NULL);
	wlr_scene_node_set_position(&under->node, 220, 180);

	/* Lower glass surface tree: shadow_anchor -> glass_anchor -> win_sbuf */
	struct wlr_scene_tree *win_tree = wlr_scene_tree_create(&scene->tree);
	assert(win_tree != NULL);
	wlr_scene_node_set_position(&win_tree->node, 200, 150);

	const float zero_col[4] = { 0.0f, 0.0f, 0.0f, 0.0f };
	struct wlr_scene_rect *win_shadow = wlr_scene_rect_create(win_tree, 300, 200, zero_col);
	struct wlr_scene_rect *win_glass = wlr_scene_rect_create(win_tree, 300, 200, zero_col);
	struct wlr_buffer *win_buf = create_dummy_buffer(300, 200);
	struct wlr_scene_buffer *win_sbuf = wlr_scene_buffer_create(win_tree, win_buf);
	assert(win_shadow && win_glass && win_sbuf);

	/* Upper glass surface tree overlapping right side of win_tree */
	struct wlr_scene_tree *pop_tree = wlr_scene_tree_create(&scene->tree);
	assert(pop_tree != NULL);
	wlr_scene_node_set_position(&pop_tree->node, 420, 180);
	struct wlr_scene_rect *pop_shadow = wlr_scene_rect_create(pop_tree, 240, 160, zero_col);
	struct wlr_scene_rect *pop_glass = wlr_scene_rect_create(pop_tree, 240, 160, zero_col);
	const float pop_col[4] = { 0.2f, 0.2f, 0.3f, 0.8f };
	struct wlr_scene_rect *pop_rect = wlr_scene_rect_create(pop_tree, 240, 160, pop_col);
	assert(pop_shadow && pop_glass && pop_rect);

	/* Overlay node strictly above both glass trees */
	const float ov_col[4] = { 0.9f, 0.8f, 0.1f, 1.0f };
	struct wlr_scene_rect *overlay = wlr_scene_rect_create(&scene->tree, 80, 40, ov_col);
	assert(overlay != NULL);
	wlr_scene_node_set_position(&overlay->node, 250, 200);

	struct wlr_box win_box = { .x = 200, .y = 150, .width = 300, .height = 200 };
	struct wlr_box pop_box = { .x = 420, .y = 180, .width = 240, .height = 160 };

	/* Commit initial scene to clear all pending damage */
	assert(wlr_scene_output_commit(so, NULL));
	assert(!wlr_kfx_scene_output_damage_intersects(so, &win_box));
	assert(!wlr_kfx_scene_output_damage_intersects_below(so, &win_shadow->node, &win_box));
	assert(!wlr_kfx_scene_output_damage_intersects_below(so, &pop_shadow->node, &pop_box));

	/* 1. Own-surface partial buffer damage on win_sbuf */
	pixman_region32_t small_dmg;
	pixman_region32_init_rect(&small_dmg, 10, 10, 10, 10);
	wlr_scene_buffer_set_buffer_with_damage(win_sbuf, win_buf, &small_dmg);
	pixman_region32_fini(&small_dmg);

	struct wlr_box inner_hit = { .x = 210, .y = 160, .width = 10, .height = 10 };
	struct wlr_box inner_clean = { .x = 400, .y = 300, .width = 20, .height = 20 };
	assert(wlr_kfx_scene_output_damage_intersects(so, &inner_hit));
	assert(!wlr_kfx_scene_output_damage_intersects(so, &inner_clean));
	assert(!wlr_kfx_scene_output_damage_intersects_below(so, &win_shadow->node, &win_box));
	assert(!wlr_kfx_scene_output_damage_intersects_below(so, &win_glass->node, &win_box));
	assert(!wlr_kfx_scene_output_damage_intersects_below(so, &pop_shadow->node, &pop_box));
	assert(wlr_scene_output_commit(so, NULL));

	/* 2. Above-surface damage on overlay */
	const float ov_col2[4] = { 0.1f, 0.9f, 0.9f, 1.0f };
	wlr_scene_rect_set_color(overlay, ov_col2);
	wlr_scene_node_set_position(&overlay->node, 430, 210);
	assert(wlr_kfx_scene_output_damage_intersects(so, &win_box));
	assert(wlr_kfx_scene_output_damage_intersects(so, &pop_box));
	assert(!wlr_kfx_scene_output_damage_intersects_below(so, &win_shadow->node, &win_box));
	assert(!wlr_kfx_scene_output_damage_intersects_below(so, &pop_shadow->node, &pop_box));
	assert(wlr_scene_output_commit(so, NULL));

	/* 3. Below-surface damage on under + node-attributed lower glass damage */
	const float under_col2[4] = { 0.8f, 0.2f, 0.2f, 1.0f };
	wlr_scene_rect_set_color(under, under_col2);
	assert(wlr_kfx_scene_output_damage_intersects_below(so, &win_shadow->node, &win_box));
	assert(!wlr_kfx_scene_output_damage_intersects_below(so, &pop_shadow->node, &pop_box));

	/* Lower glass recomputes and damages its glass anchor node */
	wlr_kfx_scene_output_damage_node_box(so, &win_glass->node, &win_box);
	/* Upper glass now sees damage below its boundary! */
	assert(wlr_kfx_scene_output_damage_intersects_below(so, &pop_shadow->node, &pop_box));
	assert(wlr_kfx_scene_output_damage_intersects_below(so, &pop_glass->node, &pop_box));
	/* Lower glass does NOT see its own glass anchor damage on the right side (outside under) */
	struct wlr_box right_only = { .x = 420, .y = 180, .width = 80, .height = 80 };
	assert(!wlr_kfx_scene_output_damage_intersects_below(so, &win_shadow->node, &right_only));
	assert(!wlr_kfx_scene_output_damage_intersects_below(so, &win_glass->node, &right_only));
	assert(wlr_scene_output_commit(so, NULL));

	/* 4. Commit cleared all recorded node and unattributed damage */
	assert(!wlr_kfx_scene_output_damage_intersects(so, &win_box));
	assert(!wlr_kfx_scene_output_damage_intersects_below(so, &win_shadow->node, &win_box));
	assert(!wlr_kfx_scene_output_damage_intersects_below(so, &pop_shadow->node, &pop_box));

	/* 5. Disabling a node below triggers unattributed damage */
	wlr_scene_node_set_enabled(&under->node, false);
	assert(wlr_kfx_scene_output_damage_intersects_below(so, &win_shadow->node, &win_box));
	assert(wlr_scene_output_commit(so, NULL));
	assert(!wlr_kfx_scene_output_damage_intersects_below(so, &win_shadow->node, &win_box));

	/* 6. Re-enable under, damage it, then destroy it before commit -> promoted cleanly */
	wlr_scene_node_set_enabled(&under->node, true);
	assert(wlr_scene_output_commit(so, NULL));
	const float under_col3[4] = { 0.4f, 0.4f, 0.9f, 1.0f };
	wlr_scene_rect_set_color(under, under_col3);
	wlr_scene_node_destroy(&under->node);
	assert(wlr_kfx_scene_output_damage_intersects_below(so, &win_shadow->node, &win_box));
	assert(wlr_scene_output_commit(so, NULL));
	assert(!wlr_kfx_scene_output_damage_intersects_below(so, &win_shadow->node, &win_box));

	/* 7. Moving a node from below win_tree to above win_tree invalidates win_tree */
	const float mover_col[4] = { 0.7f, 0.3f, 0.6f, 1.0f };
	struct wlr_scene_rect *mover = wlr_scene_rect_create(&scene->tree, 100, 100, mover_col);
	wlr_scene_node_set_position(&mover->node, 210, 160);
	wlr_scene_node_place_below(&mover->node, &win_tree->node);
	assert(wlr_scene_output_commit(so, NULL));
	wlr_scene_node_place_above(&mover->node, &win_tree->node);
	assert(wlr_kfx_scene_output_damage_intersects_below(so, &win_shadow->node, &win_box));
	assert(wlr_scene_output_commit(so, NULL));

	/* 8. Unattributed wlr_kfx_scene_output_damage_box still invalidates below */
	wlr_kfx_scene_output_damage_box(so, &win_box);
	assert(wlr_kfx_scene_output_damage_intersects_below(so, &win_shadow->node, &win_box));
	assert(wlr_scene_output_commit(so, NULL));

	wlr_scene_node_destroy(&scene->tree.node);
	wlr_buffer_drop(win_buf);
	wlr_allocator_destroy(alloc);
	wlr_renderer_destroy(renderer);
	wlr_backend_destroy(backend);
	wl_display_destroy(dpy);
	return 0;
}
