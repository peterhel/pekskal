#include "list.h"

#include <stdlib.h>
#include <string.h>
#include <strings.h>

int mu_list_add(struct mu_list *l, const char *title, const char *sub, const char *id)
{
	if (l->n == l->cap) {
		int cap = l->cap ? l->cap * 2 : 32;
		struct mu_item *v = realloc(l->v, cap * sizeof(*v));
		if (!v)
			return -1;
		l->v = v;
		l->cap = cap;
	}
	struct mu_item *it = &l->v[l->n];
	it->title = strdup(title ? title : "");
	it->sub = strdup(sub ? sub : "");
	it->id = strdup(id ? id : "");
	if (!it->title || !it->sub || !it->id) {
		free(it->title);
		free(it->sub);
		free(it->id);
		return -1;
	}
	l->n++;
	return 0;
}

void mu_list_clear(struct mu_list *l)
{
	for (int i = 0; i < l->n; i++) {
		free(l->v[i].title);
		free(l->v[i].sub);
		free(l->v[i].id);
	}
	free(l->v);
	*l = (struct mu_list){ 0 };
}

static int cmp(const void *a, const void *b)
{
	const struct mu_item *x = a, *y = b;
	int c = strcasecmp(x->title, y->title);
	return c ? c : strcmp(x->title, y->title);
}

void mu_list_sort(struct mu_list *l)
{
	if (l->n > 1)
		qsort(l->v, l->n, sizeof(*l->v), cmp);
}
