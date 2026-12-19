#ifndef ASTEROIDZ_BIND_MATCH_H
#define ASTEROIDZ_BIND_MATCH_H

/* Does a bind match what was pressed? One answer for key, global-key, mouse,
 * axis and gesture binds. Pure: no wlroots, so it is unit-tested on its own
 * (tests/bind-match.c). What each kind of bind matches besides modifiers --
 * a button, a scroll direction, a finger count -- is a plain comparison at its
 * call site; the two rules that are easy to get subtly different live here. */

#include <stdbool.h>
#include <stdint.h>
#include <xkbcommon/xkbcommon.h>

enum { KEY_TYPE_CODE, KEY_TYPE_SYM };

typedef struct {
	uint32_t keycode1;
	uint32_t keycode2;
	uint32_t keycode3;
} MultiKeycode;

typedef struct {
	xkb_keysym_t keysym;
	MultiKeycode keycode;
	int32_t type;
} KeySymCode;

/* WLR_MODIFIER_CAPS; asteroidz.c asserts they agree. Caps Lock is a lock, not
 * a modifier anyone holds, and must not stop a bind from firing. */
enum { BIND_MOD_CAPS = 1u << 1 };

static inline bool bind_mods_match(uint32_t held, uint32_t bound) {
	return (held & ~BIND_MOD_CAPS) == (bound & ~BIND_MOD_CAPS);
}

/* A keysym bind matches case-insensitively (Shift+a arrives as `A`), a keycode
 * bind matches any of its three codes. */
static inline bool bind_key_match(const KeySymCode *k, xkb_keysym_t sym,
								  uint32_t keycode) {
	if (k->type == KEY_TYPE_SYM)
		return k->keysym != XKB_KEY_NoSymbol &&
			   xkb_keysym_to_lower(sym) == xkb_keysym_to_lower(k->keysym);
	return keycode != 0 &&
		   (keycode == k->keycode.keycode1 || keycode == k->keycode.keycode2 ||
			keycode == k->keycode.keycode3);
}

#endif
