#ifndef AZ_MONITOR_RULE_SCHEMA_H
#define AZ_MONITOR_RULE_SCHEMA_H

#include "kdl.h"
#include <stddef.h>
#include <stdint.h>

typedef struct {
	char *name;					 // Monitor name
	char *make, *model, *serial; // may be NULL
	int32_t rr;					 // Rotate and flip (assume integer)
	float scale;				 // Monitor scale factor
	int32_t x, y;				 // Monitor position
	int32_t width, height;		 // Monitor resolution
	float refresh;				 // Refresh rate
	int32_t vrr;				 // variable refresh rate
	int32_t custom;				 // enable custom mode
	int32_t hdr;				 // enable HDR (BT.2020 + PQ) output
	int32_t disable;			 // keep this output disabled
	int32_t bitdepth;			 // framebuffer bit depth (8 or 10, 0 = auto)
	float hdr_max_luminance;	 // display peak luminance (cd/m2), 0 = unset
	float hdr_min_luminance;	 // display min luminance (cd/m2), 0 = unset
	float hdr_max_fall;			 // max frame-average luminance, 0 = unset
	char *icc_profile;			 // ICC/ICM profile path (SDR mode), NULL = none
} ConfigMonitorRule;

static inline ConfigMonitorRule monitor_rule_defaults(void) {
	return (ConfigMonitorRule){
		.x = INT32_MAX,
		.y = INT32_MAX,
		.width = -1,
		.height = -1,
		.rr = -1,
		.vrr = -1,
		.custom = -1,
		.hdr = -1,
		.disable = -1,
		.bitdepth = -1,
		.hdr_max_luminance = -1,
		.hdr_min_luminance = -1,
		.hdr_max_fall = -1,
	};
}

/* The effective rule borrows strings from the matching configuration. */
static inline void monitor_rule_merge(ConfigMonitorRule *out,
									  const ConfigMonitorRule *r) {
	if (r->width > 0)
		out->width = r->width;
	if (r->height > 0)
		out->height = r->height;
	if (r->refresh > 0)
		out->refresh = r->refresh;
	if (r->x != INT32_MAX)
		out->x = r->x;
	if (r->y != INT32_MAX)
		out->y = r->y;
	if (r->scale > 0)
		out->scale = r->scale;
	if (r->rr >= 0)
		out->rr = r->rr;
	if (r->vrr >= 0)
		out->vrr = r->vrr;
	if (r->custom >= 0)
		out->custom = r->custom;
	if (r->hdr >= 0)
		out->hdr = r->hdr;
	if (r->disable >= 0)
		out->disable = r->disable;
	if (r->bitdepth >= 0)
		out->bitdepth = r->bitdepth;
	if (r->hdr_max_luminance >= 0)
		out->hdr_max_luminance = r->hdr_max_luminance;
	if (r->hdr_min_luminance >= 0)
		out->hdr_min_luminance = r->hdr_min_luminance;
	if (r->hdr_max_fall >= 0)
		out->hdr_max_fall = r->hdr_max_fall;
	if (r->icc_profile)
		out->icc_profile = r->icc_profile;
}

static inline void monitor_rule_finish(ConfigMonitorRule *r) {
	free(r->name);
	free(r->make);
	free(r->model);
	free(r->serial);
	free(r->icc_profile);
}

enum monitor_kind { MON_STRING, MON_INT, MON_FLOAT, MON_DEPTH };

static const struct monitor_field {
	const char *key, *alias;
	enum monitor_kind kind;
	size_t offset;
	double min, max;
} monitor_fields[] = {
#define FIELD(member, alias, type, lo, hi)                                     \
	{#member, alias, type, offsetof(ConfigMonitorRule, member), lo, hi}
	FIELD(name, NULL, MON_STRING, 0, 0),
	FIELD(make, NULL, MON_STRING, 0, 0),
	FIELD(model, NULL, MON_STRING, 0, 0),
	FIELD(serial, NULL, MON_STRING, 0, 0),
	FIELD(icc_profile, "icc-profile", MON_STRING, 0, 0),
	FIELD(rr, NULL, MON_INT, 0, 7),
	FIELD(x, NULL, MON_INT, INT32_MIN, INT32_MAX),
	FIELD(y, NULL, MON_INT, INT32_MIN, INT32_MAX),
	FIELD(width, NULL, MON_INT, 1, INT32_MAX),
	FIELD(height, NULL, MON_INT, 1, INT32_MAX),
	FIELD(vrr, NULL, MON_INT, 0, 1),
	FIELD(custom, NULL, MON_INT, 0, 1),
	FIELD(hdr, NULL, MON_INT, 0, 1),
	FIELD(disable, NULL, MON_INT, 0, 1),
	FIELD(scale, NULL, MON_FLOAT, 0.001, 1000),
	FIELD(refresh, NULL, MON_FLOAT, 0.001, 1000),
	FIELD(hdr_max_luminance, "max-luminance", MON_FLOAT, 0, 10000),
	FIELD(hdr_min_luminance, "min-luminance", MON_FLOAT, 0, 100),
	FIELD(hdr_max_fall, "max-fall", MON_FLOAT, 0, 10000),
	FIELD(bitdepth, "bit-depth", MON_DEPTH, 8, 10),
#undef FIELD
};

static bool monitor_rule_set(ConfigMonitorRule *r, const char *key,
							 const char *value) {
	for (size_t i = 0; i < sizeof(monitor_fields) / sizeof(*monitor_fields);
		 i++) {
		const struct monitor_field *f = &monitor_fields[i];
		if (strcmp(key, f->key) && (!f->alias || strcmp(key, f->alias)))
			continue;
		void *dst = (char *)r + f->offset;
		if (f->kind == MON_STRING) {
			char *copy = strdup(value);
			if (!copy)
				return false;
			free(*(char **)dst);
			*(char **)dst = copy;
			return true;
		}
		/* Preserve the existing atoi/atof conversions and clamping. */
		double n = f->kind == MON_FLOAT ? atof(value) : atoi(value);
		if (f->kind == MON_DEPTH && n != f->min && n != f->max) {
			fprintf(stderr, "Monitor rule bitdepth must be 8 or 10\n");
			return false;
		}
		n = n < f->min ? f->min : n > f->max ? f->max : n;
		if (f->kind == MON_FLOAT)
			*(float *)dst = (float)n;
		else
			*(int32_t *)dst = (int32_t)n;
		return true;
	}
	fprintf(stderr, "Unknown monitor rule option: %s\n", key);
	return false;
}

/* Consume the temporary rule on every path. Failed rules must never
 * participate in merging, even when the caller continues a live reload. */
static bool monitor_rule_append(ConfigMonitorRule **rules, int32_t *count,
								ConfigMonitorRule *r, bool valid) {
	if (valid && !r->name && !r->make && !r->model && !r->serial) {
		fprintf(stderr, "Monitor rule needs a name, make, model or serial\n");
		valid = false;
	}
	if (valid && *count < INT32_MAX &&
		(size_t)*count < SIZE_MAX / sizeof(**rules)) {
		ConfigMonitorRule *next =
			realloc(*rules, ((size_t)*count + 1) * sizeof(*next));
		if (next) {
			*rules = next;
			next[(*count)++] = *r;
			return true;
		}
	}
	fprintf(stderr, "Discarding monitor rule\n");
	monitor_rule_finish(r);
	return false;
}

static char *monitor_trim(char *s) {
	while (isspace((unsigned char)*s))
		s++;
	char *end = s + strlen(s);
	while (end > s && isspace((unsigned char)end[-1]))
		*--end = 0;
	return s;
}

static bool monitor_rule_fields(ConfigMonitorRule *r, char *value) {
	char *save = NULL;
	bool ok = true;
	for (char *token = strtok_r(value, ",", &save); token;
		 token = strtok_r(NULL, ",", &save)) {
		char *colon = strchr(token, ':');
		if (!colon) {
			fprintf(stderr, "Malformed monitor rule field: %s\n", token);
			ok = false;
			break;
		}
		*colon = 0;
		if (!monitor_rule_set(r, monitor_trim(token),
							  monitor_trim(colon + 1))) {
			ok = false;
			break;
		}
	}
	return ok;
}

static bool monitor_rule_legacy(ConfigMonitorRule **rules, int32_t *count,
								char *value) {
	ConfigMonitorRule r = monitor_rule_defaults();
	bool ok = monitor_rule_fields(&r, value);
	return monitor_rule_append(rules, count, &r, ok);
}

/* A monitorrule leaf can have several comma-delimited arguments. Read
 * each in turn rather than truncating a joined string at the leaf limit. */
static bool monitor_rule_leaf(ConfigMonitorRule **rules, int32_t *count,
							  const KdlNode *node) {
	ConfigMonitorRule r = monitor_rule_defaults();
	bool ok = true;
	for (size_t i = 0; ok && i < node->n_args; i++) {
		char *value = strdup(kdl_legacy_value(&node->args[i]));
		ok = value && monitor_rule_fields(&r, value);
		free(value);
	}
	return monitor_rule_append(rules, count, &r, ok);
}

static bool monitor_rule_output(ConfigMonitorRule **rules, int32_t *count,
								const KdlNode *node) {
	ConfigMonitorRule r = monitor_rule_defaults();
	bool ok = true;
	if (node->n_args) {
		const char *name = kdl_legacy_value(&node->args[0]);
		size_t len = strlen(name) + 3;
		r.name = malloc(len);
		ok = r.name != NULL;
		if (ok)
			snprintf(r.name, len, "^%s$", name);
	}
	for (size_t i = 0; ok && i < node->n_children; i++) {
		const KdlNode *ch = &node->children[i];
		ok = monitor_rule_set(
			&r, ch->name, ch->n_args ? kdl_legacy_value(&ch->args[0]) : "1");
	}
	return monitor_rule_append(rules, count, &r, ok);
}
#endif
