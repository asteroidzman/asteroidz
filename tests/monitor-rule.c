#include "config/monitor-rule-schema.h"
#include <assert.h>

static ConfigMonitorRule *rules;
static int32_t count;

static bool output(const char *text) {
	KdlDocument doc;
	char err[256];
	assert(kdl_parse(text, &doc, err, sizeof(err)));
	assert(doc.n_nodes == 1);
	bool ok = !strcmp(doc.nodes->name, "output")
				  ? monitor_rule_output(&rules, &count, doc.nodes)
				  : monitor_rule_leaf(&rules, &count, doc.nodes);
	kdl_free(&doc);
	return ok;
}

int main(void) {
	char legacy[] =
		" name: ^DP-1$ ,rr:9,width:1920,height:1080,scale:1.5,"
		"refresh:59.94,vrr:1,hdr:1,bitdepth:10,hdr_max_luminance:15000,"
		"hdr_min_luminance:0.05,hdr_max_fall:300,icc_profile:/tmp/path.icc";
	assert(monitor_rule_legacy(&rules, &count, legacy));
	assert(output(
		"output \"DP-1\" { rr 9; width 1920; height 1080; scale 1.5;"
		"refresh 59.94; vrr true; hdr; bit-depth 10; max-luminance 15000;"
		"min-luminance 0.05; max-fall 300; icc-profile \"/tmp/path.icc\" }"));
	assert(count == 2);
	for (int i = 0; i < count; i++) {
		ConfigMonitorRule *r = &rules[i];
		assert(!strcmp(r->name, "^DP-1$") && r->rr == 7);
		assert(r->width == 1920 && r->height == 1080 && r->scale == 1.5f);
		assert(r->refresh == 59.94f && r->vrr == 1 && r->hdr == 1);
		assert(r->bitdepth == 10 && r->hdr_max_luminance == 10000);
		assert(r->hdr_min_luminance == 0.05f && r->hdr_max_fall == 300);
		assert(!strcmp(r->icc_profile, "/tmp/path.icc"));
	}

	char invalid[] = "make:acme,icc_profile:a,icc_profile:b,bitdepth:9";
	char missing[] = "width:123";
	assert(!monitor_rule_legacy(&rules, &count, invalid));
	assert(!monitor_rule_legacy(&rules, &count, missing));
	assert(!output("output \"DP-1\" { hdr; unknown 1 }"));
	assert(!output("output \"DP-1\" { bit-depth 12 }"));
	assert(!output("output { hdr }"));
	assert(count == 2);

	char text[4096];
	snprintf(text, sizeof(text),
			 "output \"DP-1\" { icc-profile \"/a,b/%03000d.icc\"; hdr false }",
			 1);
	assert(output(text));
	assert(count == 3);
	ConfigMonitorRule merged = monitor_rule_defaults();
	monitor_rule_merge(&merged, &rules[0]);
	monitor_rule_merge(&merged, &rules[2]);
	assert(merged.width == 1920 && merged.hdr == 0 && merged.bitdepth == 10);
	assert(merged.x == INT32_MAX && merged.disable == -1);
	assert(strlen(merged.icc_profile) == 3009);
	assert(!strncmp(merged.icc_profile, "/a,b/", 5));
	assert(!strcmp(merged.icc_profile + 3004, "1.icc"));
	snprintf(text, sizeof(text),
			 "monitorrule \"name:DP-1\" \"icc_profile:%03000d,hdr:1\"", 1);
	assert(output(text));
	assert(count == 4 && strlen(rules[3].icc_profile) == 3000 &&
		   rules[3].hdr == 1);
	for (int i = 0; i < count; i++)
		monitor_rule_finish(&rules[i]);
	free(rules);
}
