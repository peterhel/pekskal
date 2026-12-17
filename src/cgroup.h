/*
 * Apparnas cgroups (v2), för att kunna frysa dem när skärmen släcks: varje app som skalet startar
 * hamnar i en egen cgroup ROOT/app-<ruta>, och allt den startar följer med. Frys = '1' till
 * cgroup.freeze, tina = '0'.
 * - ROOT är skalets egen cgroup (raden '0::/…' i /proc/self/cgroup, under /sys/fs/cgroup), om
 *   inget annat sägs (--cgroup). pekskal.service har Delegate=yes. Går ROOT inte att skriva i
 *   fryses inget: en rad i loggen, och apparna startas som vanligt.
 * - Barnet lägger sig självt i sin cgroup (pk_cg_enter, '0' till cgroup.procs) efter fork, medan
 *   det ännu är root, så att inget det startar hinner hamna utanför.
 * - Vid start tinas och tas app-* som ett tidigare skal lämnat efter sig bort (de som ännu har
 *   processer står kvar, tinade); vid avslut likaså.
 */
#ifndef PK_CGROUP_H
#define PK_CGROUP_H

#include <stdbool.h>
#include <stdio.h>

#define PK_CG_MOUNT "/sys/fs/cgroup"
#define PK_CG_PATH_MAX 256

struct pk_cgroup {
	char root[PK_CG_PATH_MAX];
	bool ok; /* root går att skriva i */
	FILE *log;
};

/* Skalets egen cgroup ur proc_file (/proc/self/cgroup) under mount: 0 och sökvägen i out, -1 om
 * raden för v2 ('0::') saknas. */
int pk_cg_own(const char *proc_file, const char *mount, char *out, size_t size);
/* root NULL = skalets egen; "" = av. Städar upp efter ett tidigare skal. -1 om inget kommer att
 * frysas (ok = false). */
int pk_cg_init(struct pk_cgroup *cg, const char *root, FILE *log);
/* Tina och ta bort alla app-* (de som är tomma). */
void pk_cg_finish(struct pk_cgroup *cg);
/* Skapa appens cgroup för ruta i (finns den redan används den): 0 och sökvägen i out, -1 vid fel
 * eller om cgroups är av. */
int pk_cg_app_dir(struct pk_cgroup *cg, int i, char *out, size_t size);
/* Frys eller tina appens cgroup. -1 vid fel (en rad i loggen). */
int pk_cg_freeze(struct pk_cgroup *cg, int i, bool frozen);
/* Ta bort appens cgroup om den är tom (fel tyst: den används igen vid nästa start). */
void pk_cg_remove(struct pk_cgroup *cg, int i);
/* I barnet: flytta den anropande processen till dir. Bara open/write/close. -1 vid fel. */
int pk_cg_enter(const char *dir);

#endif
