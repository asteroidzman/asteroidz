/* The bind matcher: modifiers with Caps Lock ignored, keys case-insensitively
 * by keysym or by any of three keycodes. */
#include <assert.h>
#include <stdio.h>

#include "dispatch/bind_match.h"

enum { SHIFT = 1u << 0, CAPS = 1u << 1, CTRL = 1u << 2, LOGO = 1u << 6 };

int main(void) {
	assert(bind_mods_match(LOGO, LOGO));
	assert(bind_mods_match(LOGO | CAPS, LOGO)); /* Caps Lock on */
	assert(bind_mods_match(LOGO, LOGO | CAPS));
	assert(!bind_mods_match(LOGO | SHIFT, LOGO));
	assert(!bind_mods_match(LOGO, LOGO | CTRL));
	assert(bind_mods_match(CAPS, 0)); /* "no modifier" with Caps Lock on */

	KeySymCode sym = {.keysym = XKB_KEY_a, .type = KEY_TYPE_SYM};
	assert(bind_key_match(&sym, XKB_KEY_a, 38));
	assert(bind_key_match(&sym, XKB_KEY_A, 38)); /* Shift+a arrives as A */
	assert(!bind_key_match(&sym, XKB_KEY_b, 56));
	KeySymCode upper = {.keysym = XKB_KEY_A, .type = KEY_TYPE_SYM};
	assert(bind_key_match(&upper, XKB_KEY_a, 38));
	KeySymCode none = {.keysym = XKB_KEY_NoSymbol, .type = KEY_TYPE_SYM};
	assert(!bind_key_match(&none, XKB_KEY_NoSymbol, 0));

	KeySymCode code = {.keycode = {38, 50, 0}, .type = KEY_TYPE_CODE};
	assert(bind_key_match(&code, XKB_KEY_NoSymbol, 38));
	assert(bind_key_match(&code, XKB_KEY_NoSymbol, 50));
	assert(!bind_key_match(&code, XKB_KEY_NoSymbol, 39));
	assert(!bind_key_match(&code, XKB_KEY_NoSymbol, 0)); /* unused slot */
	assert(!bind_key_match(&code, XKB_KEY_a, 39)); /* a keysym does not count */

	printf("bind-match: ok\n");
	return 0;
}
