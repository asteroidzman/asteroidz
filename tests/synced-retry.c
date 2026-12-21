#include <assert.h>
#include "render/az_synced_retry.h"

int main(void) {
	struct az_synced_retry a = {0}, b = {0};
	assert(!az_request_torn(&a, false));
	assert(az_request_torn(&a, true));
	assert(az_retry_scanout_synced(true, AZ_SCANOUT_KMS_REFUSED));
	assert(!az_retry_scanout_synced(false, AZ_SCANOUT_KMS_REFUSED));
	assert(!az_retry_scanout_synced(true, AZ_SCANOUT_NO_CANDIDATE));
	/* Successful same-frame retry creates no debt for the next frame. */
	assert(!az_retry_complete(&a, true, false, true));
	az_scanout_landed(&a, 1, 7);
	assert(az_skip_scanout(&a, false, 1, 7));
	assert(!az_skip_scanout(&a, true, 1, 7));
	assert(!az_skip_scanout(&a, false, 2, 7));
	assert(!az_skip_scanout(&a, false, 1, 8));

	assert(!az_retry_complete(&a, true, true, false));
	for (int i = 0; i < 3; i++) {
		assert(!az_request_torn(&a, true));
		assert(!az_skip_scanout(&a, false, 1, 7));
		assert(az_request_torn(&b, true));
		assert(!az_retry_complete(&a, true, false, false));
	}
	assert(az_retry_complete(&a, true, false, true));
	assert(az_request_torn(&a, true));
	assert(!az_retry_complete(&a, true, false, false));
	assert(!az_retry_complete(&a, false, false, false));
	assert(az_retry_complete(&a, false, false, true));
	assert(!az_retry_complete(&a, false, false, true));
	assert(az_request_torn(&a, true));
}
