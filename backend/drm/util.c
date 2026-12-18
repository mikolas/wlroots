#include <assert.h>
#include <drm_fourcc.h>
#include <drm_mode.h>
#include <drm.h>
#include <libdisplay-info/cvt.h>
#include <libdisplay-info/edid.h>
#include <libdisplay-info/info.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wlr/kfx/scene.h>
#include <wlr/util/log.h>
#include "backend/drm/drm.h"
#include "backend/drm/util.h"

int32_t calculate_refresh_rate(const drmModeModeInfo *mode) {
	int32_t refresh = (mode->clock * 1000000LL / mode->htotal +
		mode->vtotal / 2) / mode->vtotal;

	if (mode->flags & DRM_MODE_FLAG_INTERLACE) {
		refresh *= 2;
	}

	if (mode->flags & DRM_MODE_FLAG_DBLSCAN) {
		refresh /= 2;
	}

	if (mode->vscan > 1) {
		refresh /= mode->vscan;
	}

	return refresh;
}

enum wlr_output_mode_aspect_ratio get_picture_aspect_ratio(const drmModeModeInfo *mode) {
	switch (mode->flags & DRM_MODE_FLAG_PIC_AR_MASK) {
	case DRM_MODE_FLAG_PIC_AR_NONE:
		return WLR_OUTPUT_MODE_ASPECT_RATIO_NONE;
	case DRM_MODE_FLAG_PIC_AR_4_3:
		return WLR_OUTPUT_MODE_ASPECT_RATIO_4_3;
	case DRM_MODE_FLAG_PIC_AR_16_9:
		return WLR_OUTPUT_MODE_ASPECT_RATIO_16_9;
	case DRM_MODE_FLAG_PIC_AR_64_27:
		return WLR_OUTPUT_MODE_ASPECT_RATIO_64_27;
	case DRM_MODE_FLAG_PIC_AR_256_135:
		return WLR_OUTPUT_MODE_ASPECT_RATIO_256_135;
	default:
		wlr_log(WLR_ERROR, "Unknown mode picture aspect ratio: %u",
			mode->flags & DRM_MODE_FLAG_PIC_AR_MASK);
		return WLR_OUTPUT_MODE_ASPECT_RATIO_NONE;
	}
}

static void kfx_edid_scan_did2_cta_hdr(const uint8_t *data, size_t len,
		bool *out_bt2020, bool *out_pq,
		float *out_max_cll, float *out_max_fall, float *out_min_luma) {
	if (data == NULL || len < 256) {
		return;
	}
	for (size_t off = 128; off + 128 <= len; off += 128) {
		const uint8_t *b = data + off;
		if (b[0] != 0x70 || (b[1] & 0xF0) != 0x20) {
			continue;
		}
		uint8_t ext_sum = 0;
		for (size_t i = 0; i < 128; i++) {
			ext_sum = (uint8_t)(ext_sum + b[i]);
		}
		if (ext_sum != 0) {
			continue;
		}
		uint8_t section_len = b[2];
		if (section_len == 0 || section_len > 121) {
			continue;
		}
		uint8_t did_sum = 0;
		for (size_t i = 1; i <= (size_t)section_len + 5; i++) {
			did_sum = (uint8_t)(did_sum + b[i]);
		}
		if (did_sum != 0) {
			continue;
		}

		const uint8_t *p = b + 5;
		const uint8_t *end = b + 5 + section_len;
		while (p + 3 <= end) {
			uint8_t tag = p[0];
			uint8_t dlen = p[2];
			if (tag == 0 && dlen == 0) {
				break;
			}
			if (p + 3 + dlen > end) {
				break;
			}
			if (tag == 0x81) {
				const uint8_t *c = p + 3;
				const uint8_t *cend = p + 3 + dlen;
				while (c < cend) {
					uint8_t hdr = c[0];
					uint8_t ctag = hdr >> 5;
					uint8_t clen = hdr & 0x1F;
					if (c + 1 + clen > cend) {
						break;
					}
					if (ctag == 7 && clen >= 2) {
						uint8_t ext_tag = c[1];
						if (ext_tag == 0x05 && clen >= 3) {
							if ((c[2] & 0xE0) != 0) {
								*out_bt2020 = true;
							}
						} else if (ext_tag == 0x06 && clen >= 3) {
							uint8_t eotf = c[2];
							uint8_t sm = c[3];
							if ((eotf & 0x04) != 0 && (sm & 0x01) != 0) {
								*out_pq = true;
								float max_luma = (clen >= 4 && c[4] != 0)
									? 50.0f * powf(2.0f, (float)c[4] / 32.0f)
									: 0.0f;
								float max_fall = (clen >= 5 && c[5] != 0)
									? 50.0f * powf(2.0f, (float)c[5] / 32.0f)
									: 0.0f;
								float min_luma = (clen >= 6 && c[6] != 0 && max_luma > 0.0f)
									? max_luma * powf((float)c[6] / 255.0f, 2.0f) / 100.0f
									: 0.0f;
								if (max_luma > 0.0f) {
									*out_max_cll = max_luma;
								}
								if (max_fall > 0.0f) {
									*out_max_fall = max_fall;
								}
								if (min_luma > 0.0f) {
									*out_min_luma = min_luma;
								}
							}
						}
					}
					c += 1 + clen;
				}
			}
			p += 3 + dlen;
		}
	}
}

static bool edid_validate_checksums(const uint8_t *data, size_t len) {
	if (data == NULL || len < 128 || (len % 128) != 0) {
		return false;
	}
	for (size_t off = 0; off < len; off += 128) {
		uint8_t sum = 0;
		for (size_t i = 0; i < 128; i++) {
			sum = (uint8_t)(sum + data[off + i]);
		}
		if (sum != 0) {
			return false;
		}
	}
	return true;
}

bool wlr_kfx_edid_parse_hdr_caps(const uint8_t *edid, size_t len,
		struct wlr_kfx_output_hdr_caps *out) {
	if (out == NULL) {
		return false;
	}
	*out = (struct wlr_kfx_output_hdr_caps){0};
	if (!edid_validate_checksums(edid, len)) {
		return false;
	}
	struct di_info *info = di_info_parse_edid(edid, len);
	if (info == NULL) {
		return false;
	}

	const struct di_supported_signal_colorimetry *colorimetry =
		di_info_get_supported_signal_colorimetry(info);
	bool has_bt2020 = colorimetry != NULL &&
		(colorimetry->bt2020_cycc || colorimetry->bt2020_ycc || colorimetry->bt2020_rgb);

	const struct di_hdr_static_metadata *hdr = di_info_get_hdr_static_metadata(info);
	bool has_pq = hdr != NULL && hdr->type1 && hdr->pq;
	float max_cll = (hdr != NULL && hdr->desired_content_max_luminance > 0.0f)
		? hdr->desired_content_max_luminance : 0.0f;
	float max_fall = (hdr != NULL && hdr->desired_content_max_frame_avg_luminance > 0.0f)
		? hdr->desired_content_max_frame_avg_luminance : 0.0f;
	float min_luma = (hdr != NULL && hdr->desired_content_min_luminance > 0.0f)
		? hdr->desired_content_min_luminance : 0.0f;

	di_info_destroy(info);

	if (!has_bt2020 || !has_pq || max_cll <= 0.0f) {
		kfx_edid_scan_did2_cta_hdr(edid, len, &has_bt2020, &has_pq,
			&max_cll, &max_fall, &min_luma);
	}

	out->supported = has_bt2020 && has_pq;
	if (out->supported) {
		out->max_cll_nits = max_cll;
		out->max_fall_nits = max_fall;
		out->min_luma_nits = min_luma;
	}
	return true;
}

void parse_edid(struct wlr_drm_connector *conn, size_t len, const uint8_t *data) {
	struct wlr_output *output = &conn->output;

	free(output->make);
	free(output->model);
	free(output->serial);
	output->make = NULL;
	output->model = NULL;
	output->serial = NULL;
	output->supported_primaries = 0;
	output->supported_transfer_functions = 0;
	conn->hdr_max_cll_nits = 0.0f;
	conn->hdr_max_fall_nits = 0.0f;
	conn->hdr_min_luma_nits = 0.0f;

	struct di_info *info = di_info_parse_edid(data, len);
	if (info == NULL) {
		wlr_log(WLR_ERROR, "Failed to parse EDID");
		return;
	}

	const struct di_edid *edid = di_info_get_edid(info);
	const struct di_edid_vendor_product *vendor_product = di_edid_get_vendor_product(edid);
	char pnp_id[] = {
		vendor_product->manufacturer[0],
		vendor_product->manufacturer[1],
		vendor_product->manufacturer[2],
		'\0',
	};
	const char *manu = get_pnp_manufacturer(vendor_product->manufacturer);
	if (!manu) {
		manu = pnp_id;
	}
	output->make = strdup(manu);

	output->model = di_info_get_model(info);
	output->serial = di_info_get_serial(info);

	const struct di_color_primaries *color_characteristics = di_info_get_default_color_primaries(info);
	if (color_characteristics->has_primaries) {
		output->default_primaries_value = (struct wlr_color_primaries) {
			.red = { .x = color_characteristics->primary[0].x, .y = color_characteristics->primary[0].y },
			.green = { .x = color_characteristics->primary[1].x, .y = color_characteristics->primary[1].y },
			.blue = { .x = color_characteristics->primary[2].x, .y = color_characteristics->primary[2].y },
			.white = { .x = color_characteristics->default_white.x, .y = color_characteristics->default_white.y },
		};
		output->default_primaries = &output->default_primaries_value;
	}

	const struct di_supported_signal_colorimetry *colorimetry = di_info_get_supported_signal_colorimetry(info);
	bool has_bt2020 = colorimetry != NULL &&
		(colorimetry->bt2020_cycc || colorimetry->bt2020_ycc || colorimetry->bt2020_rgb);

	const struct di_hdr_static_metadata *hdr_static_metadata = di_info_get_hdr_static_metadata(info);
	bool has_pq = hdr_static_metadata != NULL &&
		hdr_static_metadata->type1 && hdr_static_metadata->pq;
	float max_cll = (hdr_static_metadata != NULL && hdr_static_metadata->desired_content_max_luminance > 0.0f)
		? hdr_static_metadata->desired_content_max_luminance : 0.0f;
	float max_fall = (hdr_static_metadata != NULL && hdr_static_metadata->desired_content_max_frame_avg_luminance > 0.0f)
		? hdr_static_metadata->desired_content_max_frame_avg_luminance : 0.0f;
	float min_luma = (hdr_static_metadata != NULL && hdr_static_metadata->desired_content_min_luminance > 0.0f)
		? hdr_static_metadata->desired_content_min_luminance : 0.0f;

	di_info_destroy(info);

	bool used_did2 = false;
	if (!has_bt2020 || !has_pq || max_cll <= 0.0f) {
		bool did2_bt2020 = false, did2_pq = false;
		kfx_edid_scan_did2_cta_hdr(data, len, &did2_bt2020, &did2_pq,
			&max_cll, &max_fall, &min_luma);
		if (did2_bt2020 || did2_pq) {
			has_bt2020 = has_bt2020 || did2_bt2020;
			has_pq = has_pq || did2_pq;
			used_did2 = true;
		}
	}

	if (conn->props.colorspace != 0 && has_bt2020) {
		output->supported_primaries |= WLR_COLOR_NAMED_PRIMARIES_BT2020;
	}
	if (conn->props.hdr_output_metadata != 0 && has_pq) {
		output->supported_transfer_functions |= WLR_COLOR_TRANSFER_FUNCTION_ST2084_PQ;
		conn->hdr_max_cll_nits = max_cll;
		conn->hdr_max_fall_nits = max_fall;
		conn->hdr_min_luma_nits = min_luma;
		if (has_bt2020 && conn->props.colorspace != 0) {
			wlr_log(WLR_INFO,
				"HDR10 capabilities detected (%s) on %s: max_cll=%.1f max_fall=%.1f min_luma=%.6f cd/m^2",
				used_did2 ? "did2" : "di",
				output->name ? output->name : "unknown",
				max_cll, max_fall, min_luma);
		}
	}
}

const char *drm_connector_status_str(drmModeConnection status) {
	switch (status) {
	case DRM_MODE_CONNECTED:
		return "connected";
	case DRM_MODE_DISCONNECTED:
		return "disconnected";
	case DRM_MODE_UNKNOWNCONNECTION:
		return "unknown";
	}
	return "<unsupported>";
}

static bool is_taken(size_t n, const uint32_t arr[static n], uint32_t key) {
	for (size_t i = 0; i < n; ++i) {
		if (arr[i] == key) {
			return true;
		}
	}
	return false;
}

/*
 * Store all of the non-recursive state in a struct, so we aren't literally
 * passing 12 arguments to a function.
 */
struct match_state {
	const size_t num_conns;
	const uint32_t *restrict conns;
	const size_t num_crtcs;
	size_t score;
	size_t replaced;
	uint32_t *restrict res;
	uint32_t *restrict best;
	const uint32_t *restrict orig;
	bool exit_early;
};

/**
 * Step to process a CRTC.
 *
 * This is a naive implementation of maximum bipartite matching.
 *
 * score: The number of connectors we've matched so far.
 * replaced: The number of changes from the original solution.
 * crtc_index: The index of the current CRTC.
 *
 * This tries to match a solution as close to st->orig as it can.
 *
 * Returns whether we've set a new best element with this solution.
 */
static bool match_connectors_with_crtcs_(struct match_state *st,
		size_t score, size_t replaced, size_t crtc_index) {
	// Finished
	if (crtc_index >= st->num_crtcs) {
		if (score > st->score ||
				(score == st->score && replaced < st->replaced)) {
			st->score = score;
			st->replaced = replaced;
			memcpy(st->best, st->res, sizeof(st->best[0]) * st->num_crtcs);

			st->exit_early = (st->score == st->num_crtcs
					|| st->score == st->num_conns)
					&& st->replaced == 0;

			return true;
		} else {
			return false;
		}
	}

	bool has_best = false;

	/*
	 * Attempt to use the current solution first, to try and avoid
	 * recalculating everything
	 */
	if (st->orig[crtc_index] != UNMATCHED && !is_taken(crtc_index, st->res, st->orig[crtc_index])) {
		st->res[crtc_index] = st->orig[crtc_index];
		size_t crtc_score = st->conns[st->res[crtc_index]] != 0 ? 1 : 0;
		if (match_connectors_with_crtcs_(st, score + crtc_score, replaced, crtc_index + 1)) {
			has_best = true;
		}
	}
	if (st->exit_early) {
		return true;
	}

	if (st->orig[crtc_index] != UNMATCHED) {
		++replaced;
	}

	for (size_t candidate = 0; candidate < st->num_conns; ++candidate) {
		// We tried this earlier
		if (candidate == st->orig[crtc_index]) {
			continue;
		}

		// Not compatible
		if (!(st->conns[candidate] & (1 << crtc_index))) {
			continue;
		}

		// Already taken
		if (is_taken(crtc_index, st->res, candidate)) {
			continue;
		}

		st->res[crtc_index] = candidate;
		size_t crtc_score = st->conns[candidate] != 0 ? 1 : 0;
		if (match_connectors_with_crtcs_(st, score + crtc_score, replaced, crtc_index + 1)) {
			has_best = true;
		}

		if (st->exit_early) {
			return true;
		}
	}

	// Maybe this CRTC can't be matched
	st->res[crtc_index] = UNMATCHED;
	if (match_connectors_with_crtcs_(st, score, replaced, crtc_index + 1)) {
		has_best = true;
	}

	return has_best;
}

void match_connectors_with_crtcs(size_t num_conns,
		const uint32_t conns[static restrict num_conns],
		size_t num_crtcs, const uint32_t prev_crtcs[static restrict num_crtcs],
		uint32_t new_crtcs[static restrict num_crtcs]) {
	uint32_t solution[num_crtcs];
	for (size_t i = 0; i < num_crtcs; ++i) {
		solution[i] = UNMATCHED;
	}

	struct match_state st = {
		.num_conns = num_conns,
		.num_crtcs = num_crtcs,
		.score = 0,
		.replaced = SIZE_MAX,
		.conns = conns,
		.res = solution,
		.best = new_crtcs,
		.orig = prev_crtcs,
		.exit_early = false,
	};

	match_connectors_with_crtcs_(&st, 0, 0, 0);
}

void generate_cvt_mode(drmModeModeInfo *mode, int hdisplay, int vdisplay,
		float vrefresh) {
	// TODO: depending on capabilities advertised in the EDID, use reduced
	// blanking if possible (and update sync polarity)
	struct di_cvt_options options = {
		.red_blank_ver = DI_CVT_REDUCED_BLANKING_NONE,
		.h_pixels = hdisplay,
		.v_lines = vdisplay,
		.ip_freq_rqd = vrefresh ? vrefresh : 60,
	};
	struct di_cvt_timing timing;
	di_cvt_compute(&timing, &options);

	uint16_t hsync_start = hdisplay + timing.h_front_porch;
	uint16_t vsync_start = timing.v_lines_rnd + timing.v_front_porch;
	uint16_t hsync_end = hsync_start + timing.h_sync;
	uint16_t vsync_end = vsync_start + timing.v_sync;

	*mode = (drmModeModeInfo){
		.clock = roundf(timing.act_pixel_freq * 1000),
		.hdisplay = hdisplay,
		.vdisplay = timing.v_lines_rnd,
		.hsync_start = hsync_start,
		.vsync_start = vsync_start,
		.hsync_end = hsync_end,
		.vsync_end = vsync_end,
		.htotal = hsync_end + timing.h_back_porch,
		.vtotal = vsync_end + timing.v_back_porch,
		.vrefresh = roundf(timing.act_frame_rate),
		.flags = DRM_MODE_FLAG_NHSYNC | DRM_MODE_FLAG_PVSYNC,
	};
	snprintf(mode->name, sizeof(mode->name), "%dx%d", hdisplay, vdisplay);
}
