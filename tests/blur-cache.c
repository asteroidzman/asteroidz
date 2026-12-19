#include <assert.h>
#include <stdio.h>
#include "render/vulkan/effect/avk_blur_cache.h"

/* The validity rule of the monitor background blur cache, with no device: the
 * rule never touches one. The allocation half of the module is not linked to
 * anything below, only satisfied. */
bool avk_check(VkResult res, const char *msg) { return false; }
bool avk_find_memory_type(struct avk_device *dev, uint32_t type_bits,
	VkMemoryPropertyFlags want, uint32_t *out) { return false; }
uint32_t avk_format_bytes_per_pixel(VkFormat format) { return 0; }
struct avk_image *avk_image_alloc(struct avk_device *dev) { return NULL; }
void avk_image_destroy(struct avk_device *dev, void *image) {}
void avk_log(enum avk_log_level level, const char *fmt, ...) {}
bool avk_retire_push(struct avk_retire_queue *q, struct avk_device *dev,
	uint64_t timeline_value, avk_retire_fn fn, void *data) { return false; }
VKAPI_ATTR VkResult VKAPI_CALL vkAllocateMemory(VkDevice d,
	const VkMemoryAllocateInfo *i, const VkAllocationCallbacks *a,
	VkDeviceMemory *m) { return VK_ERROR_OUT_OF_DEVICE_MEMORY; }
VKAPI_ATTR VkResult VKAPI_CALL vkBindImageMemory(VkDevice d, VkImage i,
	VkDeviceMemory m, VkDeviceSize o) { return VK_ERROR_OUT_OF_DEVICE_MEMORY; }
VKAPI_ATTR VkResult VKAPI_CALL vkCreateImage(VkDevice d,
	const VkImageCreateInfo *i, const VkAllocationCallbacks *a, VkImage *o) {
	return VK_ERROR_OUT_OF_DEVICE_MEMORY;
}
VKAPI_ATTR VkResult VKAPI_CALL vkCreateImageView(VkDevice d,
	const VkImageViewCreateInfo *i, const VkAllocationCallbacks *a,
	VkImageView *o) { return VK_ERROR_OUT_OF_DEVICE_MEMORY; }
VKAPI_ATTR void VKAPI_CALL vkGetImageMemoryRequirements(VkDevice d, VkImage i,
	VkMemoryRequirements *r) {}

static struct avk_image image;
static const struct avk_blur_params params = { .levels = 3, .radius = 5 };
static const VkFormat fmt = VK_FORMAT_R16G16B16A16_SFLOAT;

/* Kind k built at `generation` from `source`, over 0,0 100x50. */
static void build(struct avk_blur_cache *c, enum avk_blur_cache_kind k,
		uint64_t generation, uint64_t source) {
	struct avk_blur_cache_image *ci = &c->img[k];
	ci->image = &image;
	ci->valid = true;
	ci->params = params;
	ci->generation = generation;
	ci->source_hash = source;
	ci->origin_x = ci->origin_y = 0;
	ci->width = 100;
	ci->height = 50;
	ci->format = fmt;
	/* The cache-wide record, stamped by whichever kind ran last. */
	c->generation = generation;
	c->source_hash = source;
	c->origin_x = c->origin_y = 0;
	c->width = 100;
	c->height = 50;
	c->format = fmt;
}

static enum avk_blur_cache_reason check(const struct avk_blur_cache *c,
		enum avk_blur_cache_kind k, uint64_t generation, uint64_t source) {
	return avk_blur_cache_check(c, generation, source, 0, 0, 100, 50, fmt,
		&params, k, false, false);
}

int main(void) {
	struct avk_blur_cache c = {0};
	const enum avk_blur_cache_kind P = AVK_BLUR_CACHE_PLAIN;
	const enum avk_blur_cache_kind D = AVK_BLUR_CACHE_DARK;

	assert(avk_blur_cache_check(NULL, 0, 0, 0, 0, 100, 50, fmt, &params, P,
		false, false) == AVK_BLUR_CACHE_NEVER_BUILT);
	assert(check(&c, P, 0, 1) == AVK_BLUR_CACHE_NEVER_BUILT);

	build(&c, P, 4, 7);
	assert(check(&c, P, 4, 7) == AVK_BLUR_CACHE_OK);

	/* Each identity fact is reported as itself, the forced break before all of
	 * them so that nothing can mask it. */
	assert(avk_blur_cache_check(&c, 4, 7, 0, 0, 100, 50, fmt, &params, P,
		true, false) == AVK_BLUR_CACHE_FORCED);
	assert(avk_blur_cache_check(&c, 5, 8, 0, 0, 100, 50,
		VK_FORMAT_B8G8R8A8_UNORM, &params, P, false, false)
		== AVK_BLUR_CACHE_FORMAT);
	assert(avk_blur_cache_check(&c, 5, 8, 1, 0, 100, 50, fmt, &params, P,
		false, false) == AVK_BLUR_CACHE_GEOMETRY);
	struct avk_blur_params wider = params;
	wider.radius = 6;
	assert(avk_blur_cache_check(&c, 5, 8, 0, 0, 100, 50, fmt, &wider, P,
		false, false) == AVK_BLUR_CACHE_PARAMS);
	/* A geometry or parameter change bumps the generation too; GENERATION
	 * means only that the scene said so. */
	assert(check(&c, P, 5, 8) == AVK_BLUR_CACHE_GENERATION);

	/* The dropped notification: the background changed and the generation did
	 * not. Only the source digest can see it. */
	assert(check(&c, P, 4, 8) == AVK_BLUR_CACHE_SOURCE);

	/* The wallpaper several rotations old: one kind rebuilt stamps the
	 * cache-wide record and must not certify the other. Read through the
	 * cache-wide record -- the break switch -- the stale kind passes. */
	build(&c, D, 4, 7);
	build(&c, P, 9, 11);
	assert(check(&c, D, 9, 11) == AVK_BLUR_CACHE_GENERATION);
	assert(avk_blur_cache_check(&c, 9, 11, 0, 0, 100, 50, fmt, &params, D,
		false, true) == AVK_BLUR_CACHE_OK);

	/* The dirty edge: counted where it is observed, every time. */
	struct avk_blur_cache o = {0};
	assert(avk_blur_cache_observe(&o, false) == 0);
	assert(avk_blur_cache_observe(&o, true) == 1);
	assert(avk_blur_cache_observe(&o, true) == 2);
	assert(avk_blur_cache_observe(&o, false) == 2);
	/* A frame that observed an edge and then failed to build leaves the image
	 * behind, so the next frame -- with no edge of its own -- still rebuilds. */
	build(&o, P, 2, 7);
	uint64_t g = avk_blur_cache_observe(&o, true);
	assert(check(&o, P, g, 7) == AVK_BLUR_CACHE_GENERATION);
	g = avk_blur_cache_observe(&o, false);
	assert(check(&o, P, g, 7) == AVK_BLUR_CACHE_GENERATION);

	/* The digest moves with what the backdrop is drawn from. */
	struct avk_image a = { .id = 1 }, b = { .id = 1 };
	struct avk_cmd cmd = { .type = AVK_CMD_TEXTURE, .image = &a,
		.dst = { 0, 0, 100, 50 }, .opacity = 1 };
	uint64_t h0 = avk_blur_cache_source_hash(&cmd, 1);
	cmd.image = &b;
	assert(avk_blur_cache_source_hash(&cmd, 1) == h0);
	b.content_seq = 1;
	assert(avk_blur_cache_source_hash(&cmd, 1) != h0);
	b.content_seq = 0;
	cmd.dst.x = 1;
	assert(avk_blur_cache_source_hash(&cmd, 1) != h0);
	assert(avk_blur_cache_source_hash(NULL, 0) != 0);

	printf("blur-cache: ok\n");
	return 0;
}
