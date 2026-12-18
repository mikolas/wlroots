#include <assert.h>
#include <drm_fourcc.h>
#include <stdbool.h>
#include <stdio.h>
#include <wlr/render/dmabuf.h>

#include "render/vulkan.h"

static void init_mock_renderer(struct wlr_vk_renderer *renderer,
		struct wlr_vk_device *dev, struct wlr_vk_format_props *fmt,
		struct wlr_vk_format_modifier_props *mod) {
	*mod = (struct wlr_vk_format_modifier_props){
		.props = {
			.drmFormatModifier = DRM_FORMAT_MOD_LINEAR,
			.drmFormatModifierPlaneCount = 1,
		},
		.max_extent = {
			.width = 4096,
			.height = 4096,
		},
	};
	*fmt = (struct wlr_vk_format_props){
		.format = {
			.drm = DRM_FORMAT_ARGB8888,
			.vk = VK_FORMAT_B8G8R8A8_UNORM,
		},
		.dmabuf = {
			.render_mod_count = 1,
			.render_mods = mod,
			.texture_mod_count = 1,
			.texture_mods = mod,
		},
	};
	*dev = (struct wlr_vk_device){
		.format_prop_count = 1,
		.format_props = fmt,
	};
	*renderer = (struct wlr_vk_renderer){
		.dev = dev,
	};
}

static void test_import_four_planes_mismatch(bool for_render) {
	struct wlr_vk_format_modifier_props mod;
	struct wlr_vk_format_props fmt;
	struct wlr_vk_device dev;
	struct wlr_vk_renderer renderer;
	init_mock_renderer(&renderer, &dev, &fmt, &mod);

	struct wlr_dmabuf_attributes attribs = {
		.width = 64,
		.height = 64,
		.format = DRM_FORMAT_ARGB8888,
		.modifier = DRM_FORMAT_MOD_LINEAR,
		.n_planes = WLR_DMABUF_MAX_PLANES,
		.offset = { 0, 0, 0, 0 },
		.stride = { 256, 256, 256, 256 },
		.fd = { -1, -1, -1, -1 },
	};

	VkDeviceMemory mems[WLR_DMABUF_MAX_PLANES] = {0};
	uint32_t n_mems = 123;
	bool using_mutable_srgb = true;

	VkImage img = vulkan_import_dmabuf(&renderer, &attribs, mems, &n_mems,
		for_render, &using_mutable_srgb);
	assert(img == VK_NULL_HANDLE);
	assert(n_mems == 0);
}

static void test_import_invalid_plane_count(int n_planes) {
	struct wlr_vk_format_modifier_props mod;
	struct wlr_vk_format_props fmt;
	struct wlr_vk_device dev;
	struct wlr_vk_renderer renderer;
	init_mock_renderer(&renderer, &dev, &fmt, &mod);

	struct wlr_dmabuf_attributes attribs = {
		.width = 64,
		.height = 64,
		.format = DRM_FORMAT_ARGB8888,
		.modifier = DRM_FORMAT_MOD_LINEAR,
		.n_planes = n_planes,
		.offset = { 0, 0, 0, 0 },
		.stride = { 256, 256, 256, 256 },
		.fd = { -1, -1, -1, -1 },
	};

	VkDeviceMemory mems[WLR_DMABUF_MAX_PLANES] = {0};
	uint32_t n_mems = 123;
	bool using_mutable_srgb = true;

	VkImage img = vulkan_import_dmabuf(&renderer, &attribs, mems, &n_mems,
		false, &using_mutable_srgb);
	assert(img == VK_NULL_HANDLE);
	assert(n_mems == 0);
}

int main(void) {
#ifdef NDEBUG
	fprintf(stderr, "NDEBUG must be disabled for tests\n");
	return 1;
#endif

	test_import_four_planes_mismatch(false);
	test_import_four_planes_mismatch(true);
	test_import_invalid_plane_count(0);
	test_import_invalid_plane_count(-1);
	test_import_invalid_plane_count(WLR_DMABUF_MAX_PLANES + 1);

	return 0;
}
