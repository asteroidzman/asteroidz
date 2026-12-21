#ifndef AZ_SYNCED_RETRY_H
#define AZ_SYNCED_RETRY_H

#include "az_scanout_verdict.h"

/* Per output. A failed display test changes only this attempt. A rejected
 * commit on the torn path requires a fresh state on a later frame. */
struct az_synced_retry {
	bool pending;
	uint32_t last_client;
	uint64_t last_commit;
};

static inline bool az_request_torn(const struct az_synced_retry *retry, bool torn) {
	return torn && !retry->pending;
}

static inline bool az_retry_scanout_synced(bool tearing, enum az_scanout_verdict verdict) {
	return tearing && verdict == AZ_SCANOUT_KMS_REFUSED;
}

static inline bool az_skip_scanout(const struct az_synced_retry *retry,
		bool gamma_changed, uint32_t client, uint64_t commit) {
	return !retry->pending && !gamma_changed &&
		retry->last_client == client && retry->last_commit == commit;
}

/* Return true exactly once per recovered retry, including when a different
 * presentation (e.g. a capture) supplied the successful synced flip. */
static inline bool az_retry_complete(struct az_synced_retry *retry,
		bool torn_path, bool tearing, bool landed) {
	if (!landed) {
		if (torn_path)
			retry->pending = true;
		return false;
	}
	if (tearing || !retry->pending)
		return false;
	retry->pending = false;
	return true;
}

static inline void az_scanout_landed(struct az_synced_retry *retry,
		uint32_t client, uint64_t commit) {
	retry->last_client = client;
	retry->last_commit = commit;
}
#endif
