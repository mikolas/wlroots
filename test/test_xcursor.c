#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include <wlr/xcursor.h>

static void write_le32(FILE *f, uint32_t v) {
	unsigned char b[4] = {
		(unsigned char)(v & 0xff),
		(unsigned char)((v >> 8) & 0xff),
		(unsigned char)((v >> 16) & 0xff),
		(unsigned char)((v >> 24) & 0xff),
	};
	assert(fwrite(b, 1, 4, f) == 4);
}

static void write_xcursor_file(const char *path, const uint32_t *delays, size_t count) {
	FILE *f = fopen(path, "wb");
	assert(f != NULL);

	const uint32_t magic = 0x72756358; // "Xcur"
	const uint32_t header_len = 16;
	const uint32_t file_version = 1 << 16;
	const uint32_t image_type = 0xfffd0002;
	const uint32_t image_header_len = 36;
	const uint32_t image_version = 1;
	const uint32_t nominal_size = 24;
	const uint32_t chunk_len = image_header_len + 4; // 1x1 pixel

	// File header
	write_le32(f, magic);
	write_le32(f, header_len);
	write_le32(f, file_version);
	write_le32(f, (uint32_t)count);

	// Table of contents
	uint32_t offset = header_len + (uint32_t)count * 12;
	for (size_t i = 0; i < count; i++) {
		write_le32(f, image_type);
		write_le32(f, nominal_size);
		write_le32(f, offset + (uint32_t)i * chunk_len);
	}

	// Image chunks
	for (size_t i = 0; i < count; i++) {
		write_le32(f, image_header_len);
		write_le32(f, image_type);
		write_le32(f, nominal_size);
		write_le32(f, image_version);
		write_le32(f, 1); // width
		write_le32(f, 1); // height
		write_le32(f, 0); // xhot
		write_le32(f, 0); // yhot
		write_le32(f, delays[i]);
		write_le32(f, 0xff000000); // 1x1 ARGB pixel
	}

	assert(fclose(f) == 0);
}

static void test_xcursor_theme_delays(void) {
	char tmpdir[] = "/tmp/wlr-test-xcursor-XXXXXX";
	assert(mkdtemp(tmpdir) != NULL);

	char themedir[512];
	char cursordir[512];
	char filepath[512];

	assert(snprintf(themedir, sizeof(themedir), "%s/testtheme", tmpdir) < (int)sizeof(themedir));
	assert(mkdir(themedir, 0700) == 0);

	assert(snprintf(cursordir, sizeof(cursordir), "%s/cursors", themedir) < (int)sizeof(cursordir));
	assert(mkdir(cursordir, 0700) == 0);

	const uint32_t zero_delays[] = { 0, 0 };
	assert(snprintf(filepath, sizeof(filepath), "%s/zero_delay", cursordir) < (int)sizeof(filepath));
	write_xcursor_file(filepath, zero_delays, 2);

	const uint32_t overflow_zero_delays[] = { 0x80000000u, 0x80000000u };
	assert(snprintf(filepath, sizeof(filepath), "%s/overflow_delay", cursordir) < (int)sizeof(filepath));
	write_xcursor_file(filepath, overflow_zero_delays, 2);

	const uint32_t overflow_small_delays[] = { 0x80000001u, 0x80000001u };
	assert(snprintf(filepath, sizeof(filepath), "%s/overflow_small", cursordir) < (int)sizeof(filepath));
	write_xcursor_file(filepath, overflow_small_delays, 2);

	const uint32_t mixed_zero_delays[] = { 50, 0, 50 };
	assert(snprintf(filepath, sizeof(filepath), "%s/mixed_zero", cursordir) < (int)sizeof(filepath));
	write_xcursor_file(filepath, mixed_zero_delays, 3);

	const uint32_t normal_delays[] = { 100, 200 };
	assert(snprintf(filepath, sizeof(filepath), "%s/normal_anim", cursordir) < (int)sizeof(filepath));
	write_xcursor_file(filepath, normal_delays, 2);

	const uint32_t single_delay[] = { 0 };
	assert(snprintf(filepath, sizeof(filepath), "%s/single_frame", cursordir) < (int)sizeof(filepath));
	write_xcursor_file(filepath, single_delay, 1);

	assert(setenv("XCURSOR_PATH", tmpdir, 1) == 0);

	struct wlr_xcursor_theme *theme = wlr_xcursor_theme_load("testtheme", 24);
	assert(theme != NULL);

	const uint32_t test_times[] = { 0, 1, 50, 99, 100, 299, 300, 0x7fffffffu, 0x80000000u, 0x80000001u, UINT32_MAX };

	// All-zero delays must not raise SIGFPE
	struct wlr_xcursor *zero = wlr_xcursor_theme_get_cursor(theme, "zero_delay");
	assert(zero != NULL);
	assert(zero->image_count == 2);
	assert(zero->total_delay == 0);
	for (size_t i = 0; i < sizeof(test_times) / sizeof(test_times[0]); i++) {
		int frame = wlr_xcursor_frame(zero, test_times[i]);
		assert(frame == 0);
	}

	// Overflowing sum wrapping to 0 mod 2^32 must clamp and not raise SIGFPE
	struct wlr_xcursor *overflow = wlr_xcursor_theme_get_cursor(theme, "overflow_delay");
	assert(overflow != NULL);
	assert(overflow->image_count == 2);
	assert(overflow->total_delay == UINT32_MAX);
	for (size_t i = 0; i < sizeof(test_times) / sizeof(test_times[0]); i++) {
		int frame = wlr_xcursor_frame(overflow, test_times[i]);
		assert(frame >= 0 && (unsigned int)frame < overflow->image_count);
	}
	assert(wlr_xcursor_frame(overflow, 0) == 0);
	assert(wlr_xcursor_frame(overflow, 0x7fffffffu) == 0);
	assert(wlr_xcursor_frame(overflow, 0x80000000u) == 1);
	assert(wlr_xcursor_frame(overflow, UINT32_MAX) == 0);

	// Overflowing sum wrapping to small value mod 2^32 must clamp
	struct wlr_xcursor *overflow_small = wlr_xcursor_theme_get_cursor(theme, "overflow_small");
	assert(overflow_small != NULL);
	assert(overflow_small->image_count == 2);
	assert(overflow_small->total_delay == UINT32_MAX);
	for (size_t i = 0; i < sizeof(test_times) / sizeof(test_times[0]); i++) {
		int frame = wlr_xcursor_frame(overflow_small, test_times[i]);
		assert(frame >= 0 && (unsigned int)frame < overflow_small->image_count);
	}
	assert(wlr_xcursor_frame(overflow_small, 0x80000000u) == 0);
	assert(wlr_xcursor_frame(overflow_small, 0x80000001u) == 1);

	// Mixed zero and positive delays
	struct wlr_xcursor *mixed = wlr_xcursor_theme_get_cursor(theme, "mixed_zero");
	assert(mixed != NULL);
	assert(mixed->image_count == 3);
	assert(mixed->total_delay == 100);
	for (size_t i = 0; i < sizeof(test_times) / sizeof(test_times[0]); i++) {
		int frame = wlr_xcursor_frame(mixed, test_times[i]);
		assert(frame >= 0 && (unsigned int)frame < mixed->image_count);
	}
	assert(wlr_xcursor_frame(mixed, 25) == 0);
	assert(wlr_xcursor_frame(mixed, 75) == 1);

	// Normal animated cursor timing is preserved
	struct wlr_xcursor *normal = wlr_xcursor_theme_get_cursor(theme, "normal_anim");
	assert(normal != NULL);
	assert(normal->image_count == 2);
	assert(normal->total_delay == 300);
	assert(wlr_xcursor_frame(normal, 0) == 0);
	assert(wlr_xcursor_frame(normal, 99) == 0);
	assert(wlr_xcursor_frame(normal, 100) == 1);
	assert(wlr_xcursor_frame(normal, 299) == 1);
	assert(wlr_xcursor_frame(normal, 300) == 0);

	// Single-frame cursor
	struct wlr_xcursor *single = wlr_xcursor_theme_get_cursor(theme, "single_frame");
	assert(single != NULL);
	assert(single->image_count == 1);
	assert(wlr_xcursor_frame(single, 0) == 0);
	assert(wlr_xcursor_frame(single, 12345) == 0);

	wlr_xcursor_theme_destroy(theme);

	// Cleanup temporary files
	const char *names[] = {
		"zero_delay",
		"overflow_delay",
		"overflow_small",
		"mixed_zero",
		"normal_anim",
		"single_frame",
	};
	for (size_t i = 0; i < sizeof(names) / sizeof(names[0]); i++) {
		assert(snprintf(filepath, sizeof(filepath), "%s/%s", cursordir, names[i]) < (int)sizeof(filepath));
		assert(unlink(filepath) == 0);
	}
	assert(rmdir(cursordir) == 0);
	assert(rmdir(themedir) == 0);
	assert(rmdir(tmpdir) == 0);
}

static void test_xcursor_direct_struct(void) {
	struct wlr_xcursor_image img0 = { .delay = 10 };
	struct wlr_xcursor_image img1 = { .delay = 20 };
	struct wlr_xcursor_image *images[] = { &img0, &img1 };

	// Directly constructed cursor with total_delay == 0
	struct wlr_xcursor zero_cursor = {
		.image_count = 2,
		.images = images,
		.name = "direct_zero",
		.total_delay = 0,
	};
	assert(wlr_xcursor_frame(&zero_cursor, 0) == 0);
	assert(wlr_xcursor_frame(&zero_cursor, 1) == 0);

	// Directly constructed cursor with total_delay > sum(image delays) must not OOB
	struct wlr_xcursor mismatch_cursor = {
		.image_count = 2,
		.images = images,
		.name = "direct_mismatch",
		.total_delay = 1000,
	};
	assert(wlr_xcursor_frame(&mismatch_cursor, 0) == 0);
	assert(wlr_xcursor_frame(&mismatch_cursor, 15) == 1);
	assert(wlr_xcursor_frame(&mismatch_cursor, 500) == 1);
}

int main(void) {
#ifdef NDEBUG
	fprintf(stderr, "NDEBUG must be disabled for tests\n");
	return 1;
#endif

	test_xcursor_theme_delays();
	test_xcursor_direct_struct();
	return 0;
}
