/*
 * Den statiska tangentbordskartan som klienten får: svensk QWERTY utan döda tangenter,
 * med åäö, shift och AltGr (för @ £ $ € { [ ] } \ | ~). En tabell ger både xkb-texten som
 * skickas i wl_keyboard.keymap och översättningen tecken/keysym → keycode + modifierare.
 * Ingen libxkbcommon: kartan är skriven för hand och mods räknas som xkb:s riktiga modifierare.
 */
#ifndef PK_WL_KEYMAP_H
#define PK_WL_KEYMAP_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* Masker i wl_keyboard.modifiers (xkb:s modindex: Shift = 0, Mod5 = 7). */
#define PK_MOD_SHIFT (1u << 0)
#define PK_MOD_ALTGR (1u << 7)

#define PK_KEYSYM_BACKSPACE 0xff08
#define PK_KEYSYM_TAB 0xff09
#define PK_KEYSYM_RETURN 0xff0d
#define PK_KEYSYM_ESCAPE 0xff1b
#define PK_KEYSYM_LEFT 0xff51
#define PK_KEYSYM_UP 0xff52
#define PK_KEYSYM_RIGHT 0xff53
#define PK_KEYSYM_DOWN 0xff54
#define PK_KEYSYM_DELETE 0xffff

/* Hitta keysym i kartan: evdev-keycode (KEY_*) och modifierare som behövs. false = finns inte. */
bool pk_keymap_lookup(uint32_t keysym, uint32_t *code, uint32_t *mods);
/* Unicode-tecken → keysym. \n och \r blir Return, \b BackSpace, \t Tab. 0 om det inte går. */
uint32_t pk_keysym_from_cp(uint32_t cp);
/* Läs ett UTF-8-tecken och flytta *s. 0 vid slut; ogiltiga byte blir U+FFFD. */
uint32_t pk_utf8_next(const char **s);
/* xkb-texten (keymap-formatet XKB_V1), NUL-avslutad. *len räknar med NUL. free() efteråt. */
char *pk_keymap_string(size_t *len);

#endif
