#include "wl_keymap.h"

#include <stdio.h>
#include <stdlib.h>

#include <linux/input-event-codes.h>

struct key {
	uint16_t code;      /* evdev; xkb-keycoden är code + 8 */
	const char *name;   /* xkb-namn */
	const char *sym[3]; /* nivå 1–3: ingen, Shift, AltGr; NULL = finns inte */
	uint32_t ks[3];
};

#define LETTER(lo, up, c, n) { c, n, { #lo, #up }, { #lo[0], #up[0] } }

static const struct key keys[] = {
	{ KEY_GRAVE, "TLDE", { "section", "onehalf" }, { 0xa7, 0xbd } },
	{ KEY_1, "AE01", { "1", "exclam" }, { '1', '!' } },
	{ KEY_2, "AE02", { "2", "quotedbl", "at" }, { '2', '"', '@' } },
	{ KEY_3, "AE03", { "3", "numbersign", "sterling" }, { '3', '#', 0xa3 } },
	{ KEY_4, "AE04", { "4", "currency", "dollar" }, { '4', 0xa4, '$' } },
	{ KEY_5, "AE05", { "5", "percent", "EuroSign" }, { '5', '%', 0x20ac } },
	{ KEY_6, "AE06", { "6", "ampersand" }, { '6', '&' } },
	{ KEY_7, "AE07", { "7", "slash", "braceleft" }, { '7', '/', '{' } },
	{ KEY_8, "AE08", { "8", "parenleft", "bracketleft" }, { '8', '(', '[' } },
	{ KEY_9, "AE09", { "9", "parenright", "bracketright" }, { '9', ')', ']' } },
	{ KEY_0, "AE10", { "0", "equal", "braceright" }, { '0', '=', '}' } },
	{ KEY_MINUS, "AE11", { "plus", "question", "backslash" }, { '+', '?', '\\' } },
	{ KEY_EQUAL, "AE12", { "acute", "grave" }, { 0xb4, '`' } },
	LETTER(q, Q, KEY_Q, "AD01"),
	LETTER(w, W, KEY_W, "AD02"),
	LETTER(e, E, KEY_E, "AD03"),
	LETTER(r, R, KEY_R, "AD04"),
	LETTER(t, T, KEY_T, "AD05"),
	LETTER(y, Y, KEY_Y, "AD06"),
	LETTER(u, U, KEY_U, "AD07"),
	LETTER(i, I, KEY_I, "AD08"),
	LETTER(o, O, KEY_O, "AD09"),
	LETTER(p, P, KEY_P, "AD10"),
	{ KEY_LEFTBRACE, "AD11", { "aring", "Aring" }, { 0xe5, 0xc5 } },
	{ KEY_RIGHTBRACE, "AD12", { "diaeresis", "asciicircum", "asciitilde" }, { 0xa8, '^', '~' } },
	LETTER(a, A, KEY_A, "AC01"),
	LETTER(s, S, KEY_S, "AC02"),
	LETTER(d, D, KEY_D, "AC03"),
	LETTER(f, F, KEY_F, "AC04"),
	LETTER(g, G, KEY_G, "AC05"),
	LETTER(h, H, KEY_H, "AC06"),
	LETTER(j, J, KEY_J, "AC07"),
	LETTER(k, K, KEY_K, "AC08"),
	LETTER(l, L, KEY_L, "AC09"),
	{ KEY_SEMICOLON, "AC10", { "odiaeresis", "Odiaeresis" }, { 0xf6, 0xd6 } },
	{ KEY_APOSTROPHE, "AC11", { "adiaeresis", "Adiaeresis" }, { 0xe4, 0xc4 } },
	{ KEY_BACKSLASH, "BKSL", { "apostrophe", "asterisk" }, { '\'', '*' } },
	{ KEY_102ND, "LSGT", { "less", "greater", "bar" }, { '<', '>', '|' } },
	LETTER(z, Z, KEY_Z, "AB01"),
	LETTER(x, X, KEY_X, "AB02"),
	LETTER(c, C, KEY_C, "AB03"),
	LETTER(v, V, KEY_V, "AB04"),
	LETTER(b, B, KEY_B, "AB05"),
	LETTER(n, N, KEY_N, "AB06"),
	LETTER(m, M, KEY_M, "AB07"),
	{ KEY_COMMA, "AB08", { "comma", "semicolon" }, { ',', ';' } },
	{ KEY_DOT, "AB09", { "period", "colon" }, { '.', ':' } },
	{ KEY_SLASH, "AB10", { "minus", "underscore" }, { '-', '_' } },
	{ KEY_SPACE, "SPCE", { "space" }, { ' ' } },
	{ KEY_ESC, "ESC", { "Escape" }, { PK_KEYSYM_ESCAPE } },
	{ KEY_BACKSPACE, "BKSP", { "BackSpace" }, { PK_KEYSYM_BACKSPACE } },
	{ KEY_TAB, "TAB", { "Tab" }, { PK_KEYSYM_TAB } },
	{ KEY_ENTER, "RTRN", { "Return" }, { PK_KEYSYM_RETURN } },
	{ KEY_LEFT, "LEFT", { "Left" }, { PK_KEYSYM_LEFT } },
	{ KEY_UP, "UP", { "Up" }, { PK_KEYSYM_UP } },
	{ KEY_RIGHT, "RGHT", { "Right" }, { PK_KEYSYM_RIGHT } },
	{ KEY_DOWN, "DOWN", { "Down" }, { PK_KEYSYM_DOWN } },
	{ KEY_DELETE, "DELE", { "Delete" }, { PK_KEYSYM_DELETE } },
	{ KEY_F1, "FK01", { "F1" }, { PK_KEYSYM_F(1) } },
	{ KEY_F2, "FK02", { "F2" }, { PK_KEYSYM_F(2) } },
	{ KEY_F3, "FK03", { "F3" }, { PK_KEYSYM_F(3) } },
	{ KEY_F4, "FK04", { "F4" }, { PK_KEYSYM_F(4) } },
	{ KEY_F5, "FK05", { "F5" }, { PK_KEYSYM_F(5) } },
	{ KEY_F6, "FK06", { "F6" }, { PK_KEYSYM_F(6) } },
	{ KEY_F7, "FK07", { "F7" }, { PK_KEYSYM_F(7) } },
	{ KEY_F8, "FK08", { "F8" }, { PK_KEYSYM_F(8) } },
	{ KEY_F9, "FK09", { "F9" }, { PK_KEYSYM_F(9) } },
	{ KEY_F10, "FK10", { "F10" }, { PK_KEYSYM_F(10) } },
	{ KEY_F11, "FK11", { "F11" }, { PK_KEYSYM_F(11) } },
	{ KEY_F12, "FK12", { "F12" }, { PK_KEYSYM_F(12) } },
	{ KEY_LEFTSHIFT, "LFSH", { "Shift_L" }, { 0xffe1 } },
	{ KEY_LEFTCTRL, "LCTL", { "Control_L" }, { 0xffe3 } },
	{ KEY_RIGHTALT, "RALT", { "ISO_Level3_Shift" }, { 0xfe03 } },
};

#define NKEYS (sizeof(keys) / sizeof(keys[0]))

static const uint32_t level_mods[3] = { 0, PK_MOD_SHIFT, PK_MOD_ALTGR };

bool pk_keymap_lookup(uint32_t keysym, uint32_t *code, uint32_t *mods)
{
	if (!keysym)
		return false;
	for (size_t i = 0; i < NKEYS; i++) {
		for (int l = 0; l < 3; l++) {
			if (keys[i].sym[l] && keys[i].ks[l] == keysym) {
				*code = keys[i].code;
				*mods = level_mods[l];
				return true;
			}
		}
	}
	return false;
}

uint32_t pk_keysym_from_cp(uint32_t cp)
{
	switch (cp) {
	case '\n':
	case '\r': return PK_KEYSYM_RETURN;
	case '\b': return PK_KEYSYM_BACKSPACE;
	case '\t': return PK_KEYSYM_TAB;
	case 0x20ac: return 0x20ac; /* EuroSign, en gammal keysym */
	}
	if ((cp >= 0x20 && cp < 0x7f) || (cp >= 0xa0 && cp <= 0xff))
		return cp; /* Latin-1: keysym = kodpunkt */
	if (cp >= 0x100 && cp <= 0x10ffff)
		return 0x1000000 | cp;
	return 0;
}

char *pk_keymap_string(size_t *len)
{
	char *buf = NULL;
	size_t size = 0;
	FILE *f = open_memstream(&buf, &size);
	if (!f)
		return NULL;
	fputs("xkb_keymap {\n"
	      "xkb_keycodes \"pekskal\" {\n"
	      "\tminimum = 8;\n"
	      "\tmaximum = 255;\n",
	      f);
	for (size_t i = 0; i < NKEYS; i++)
		fprintf(f, "\t<%s> = %d;\n", keys[i].name, keys[i].code + 8);
	fputs("};\n"
	      "xkb_types \"pekskal\" {\n"
	      "\ttype \"ONE_LEVEL\" {\n"
	      "\t\tmodifiers = none;\n"
	      "\t\tlevel_name[Level1] = \"Any\";\n"
	      "\t};\n"
	      "\ttype \"TWO_LEVEL\" {\n"
	      "\t\tmodifiers = Shift;\n"
	      "\t\tmap[Shift] = Level2;\n"
	      "\t\tlevel_name[Level1] = \"Base\";\n"
	      "\t\tlevel_name[Level2] = \"Shift\";\n"
	      "\t};\n"
	      "\ttype \"PK_ALTGR\" {\n"
	      "\t\tmodifiers = Shift+Mod5;\n"
	      "\t\tmap[Shift] = Level2;\n"
	      "\t\tmap[Mod5] = Level3;\n"
	      "\t\tmap[Shift+Mod5] = Level3;\n"
	      "\t\tlevel_name[Level1] = \"Base\";\n"
	      "\t\tlevel_name[Level2] = \"Shift\";\n"
	      "\t\tlevel_name[Level3] = \"AltGr\";\n"
	      "\t};\n"
	      "};\n"
	      "xkb_compat \"pekskal\" {\n"
	      "\tinterpret Shift_L { action = SetMods(modifiers = Shift); };\n"
	      "\tinterpret Control_L { action = SetMods(modifiers = Control); };\n"
	      "\tinterpret ISO_Level3_Shift { action = SetMods(modifiers = Mod5); };\n"
	      "};\n"
	      "xkb_symbols \"pekskal\" {\n",
	      f);
	static const char *const types[] = { "ONE_LEVEL", "TWO_LEVEL", "PK_ALTGR" };
	for (size_t i = 0; i < NKEYS; i++) {
		int n = keys[i].sym[2] ? 3 : keys[i].sym[1] ? 2 : 1;
		fprintf(f, "\tkey <%s> { type = \"%s\", [ ", keys[i].name, types[n - 1]);
		for (int l = 0; l < n; l++)
			fprintf(f, "%s%s", l ? ", " : "", keys[i].sym[l]);
		fputs(" ] };\n", f);
	}
	fputs("\tmodifier_map Shift { <LFSH> };\n"
	      "\tmodifier_map Control { <LCTL> };\n"
	      "\tmodifier_map Mod5 { <RALT> };\n"
	      "};\n"
	      "};\n",
	      f);
	if (fclose(f)) {
		free(buf);
		return NULL;
	}
	*len = size + 1;
	return buf;
}
