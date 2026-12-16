/*
 * En lista med rader: album, spår, radiokanaler eller källor. Varje rad har en rubrik, en
 * underrad (artist, kan vara tom) och ett id: Jellyfin-id, sökväg eller ström-URL.
 */
#ifndef MU_LIST_H
#define MU_LIST_H

struct mu_item {
	char *title, *sub, *id;
};

struct mu_list {
	struct mu_item *v;
	int n, cap;
};

/* Kopierar strängarna (NULL blir ""). -1 om minnet tar slut. */
int mu_list_add(struct mu_list *l, const char *title, const char *sub, const char *id);
void mu_list_clear(struct mu_list *l);
/* Sortera på rubriken, skiftlägesokänsligt (ASCII). */
void mu_list_sort(struct mu_list *l);

#endif
