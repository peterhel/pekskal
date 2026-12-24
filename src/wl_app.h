/*
 * Kopplingen mellan gränssnittet (hem, tangentbord) och Wayland-klienterna, en per app:
 * - apparna kommer från applistan (pk_app_set_apps), en ruta var på hemmet; en klient som
 *   skalet inte startat (via socketen) blir en egen app med en ruta om det finns plats; den heter
 *   som sin titel (xdg_toplevel.set_title), utan titel som appen i listan vars namn eller program
 *   är dess app_id, annars som sitt app_id, och utan båda 'okänd'. Rutan och raden följer ändringar;
 * - listan kan bytas medan skalet kör (pk_app_update_apps): en app som kör behåller sin ruta, och
 *   finns den inte längre i listan blir den okänd (startas inte igen) och rutan försvinner när den
 *   gått; övriga rutor läggs ut i listans ordning;
 * - tryck på en ruta: kör appen visas den, annars startas den och laddaren (ui_load.h) visas
 *   direkt i appens läge, i samma bild som trycket, tills appen mappar och visas i dess ställe.
 *   Textraden (stående) är då '< Hem  namn  ×' (Windows-knappen = Hem) och Windows-knappen
 *   (liggande) visar raden, som för en app: Hem döljer laddaren (appen startar vidare och visas inte av sig själv), × avbryter
 *   starten med SIGTERM och SIGKILL. Ett nytt tryck på rutan under starten visar laddaren igen och
 *   startar inget. Laddaren står kvar så länge appen lever (efter launch_ms bara en rad på
 *   stderr); är processen och klienten borta innan appen visat något står 'Kunde inte starta
 *   namn' i fail_ms, sedan Hem;
 * - avkartar den visade appen sitt fönster står den kvar (svart) i remap_ms: mappar den igen
 *   inom dess (ScummVM gör om sitt fönster) visas den vidare, annars Hem, och den visas igen när
 *   den mappar om inget annat valts under tiden (som en start). Ett tryck på rutan (eller
 *   'pkctl show') för en app vars klient lever men inte har något fönster visar laddaren tills den
 *   mappar; den stängs inte. Bara en process utan klient stängs av trycket (är första
 *   processen död: felet nedan). Går klienten: Hem direkt;
 * - appen lever så länge någon process i dess processgrupp lever (barnet har en egen session), inte
 *   bara den första: avslutas sh eller en startare men det den startat lever, står appen kvar
 *   (startar, laddaren, rutan markerad) och startas inte en gång till av ett tryck; × och close når
 *   hela gruppen. Gruppen prövas var group_ms tills den är tom. En klient som ansluter via socketen
 *   från en process i gruppen blir appens klient, inte en okänd app. En process som lämnat gruppen
 *   (setsid) räknas inte;
 * - dör den första processen medan klienten har ett fönster och gruppen lever, kan klienten vara den
 *   döda processen, vars socket en annan i gruppen ärvt och inte läser (NeoChat och dess push-tjänst):
 *   den får en xdg_wm_base.ping. Medan svaret dröjer visar ett tryck på rutan (eller en visning)
 *   laddaren, inte den gamla bilden; svarar den visas appen. Utan svar på ping_ms (fryst räknas inte)
 *   kopplas klienten bort, och visades appen står 'namn svarar inte' i laddaren tills Hem eller ×;
 *   detsamma visar ett tryck på rutan när första processen är död och ingen klient finns. En klient
 *   som mappar efter att första processen dött lever;
 * - en app åt gången visas, i pk_ui_app_area från skärmens överkant till tangentbordet; den täcker
 *   textraden (och statusraden, som bara syns på hemmet). Windows-knappen (pk_app_meta) visar raden
 *   '< Hem  Esc  Meny  namn  ×' överst (ui_bar.h) i 4 s; ett andra tryck medan den syns = Hem.
 *   Ett tryck på raden går aldrig till appen. Hem döljer appen, × stänger den: xdg_toplevel.close, SIGTERM till
 *   processgruppen efter close_ms om klienten inte gått, SIGKILL efter ytterligare term_ms. Utan
 *   klient (eller med en som inte svarar, ovan): SIGTERM direkt och SIGKILL efter close_ms. Visas
 *   appen igen efter ett nytt tryck (rutan, en 'spara ändringar?'-dialog) stängs den inte; inte om
 *   visningen kommer från samma tryck som × eller SIGTERM redan är skickad;
 * - tangenttryck och pek går bara till den visade appen, annars till hemmets textrad;
 * - tangentbordet syns bara medan en app (inte en liggande) visas; hemmet visas utan det, och
 *   dashboarden går ned till skärmens kant (pk_home_set_bottom). Tgb i raden döljer eller visar det
 *   under en stående app: dold får appytan hela höjden ned till skärmens nederkant (ny yta och
 *   configure), visad samma yta som förut. Läget hör till appen och står kvar när man byter app och
 *   går tillbaka; en start börjar visat, eller dolt med '|utantgb';
 * - zwp_text_input_v3 (wl_server.h): en app som skapar ett textfält får tangentbordet dolt tills ett
 *   fält får fokus (enable), och det döljs igen när fältet tappar fokus (disable); stående som med
 *   Tgb (appytan byter storlek), liggande över appytan. Tgb gäller tills nästa enable eller disable.
 *   En enable med content_type siffror, tal, telefon eller pin ger 123-läget, annars bokstäver;
 *   tangenttrycken går som förut via wl_keyboard;
 * - tryck som går till klienten loggas: input → klientens nästa commit → flip;
 * - rutan för en app som kör har en liten markering; visas appen nollas rutans olästa notiser
 *   (pk_home_set_tile_unread, wake.h);
 * - skärmen följer plattan (pk_app_set_device_rot): hemmet, appar, raden, laddaren och
 *   tangentbordet läggs ut för den vridna skärmen (surface.h), och den visade appen får en ny
 *   configure i appytans nya storlek. Undantag: en app med '|landscape' visas alltid liggande, i
 *   plattans liggande läge, eller det senaste liggande (först läge 1, bilden vriden medurs) när
 *   plattan står; en app med '|stående' på samma sätt alltid stående. Hemmet följer plattan;
 * - en app med '|landscape' täcker hela skärmen, utan textrad och tangentbord. Windows-knappen
 *   (pk_app_meta) visar raden '< Hem  Esc  Meny  namn  ×' överst (ui_bar.h) i 4 s; Esc skickar Esc
 *   och Meny Ctrl+F5 till appen (ScummVM). Ett andra tryck medan raden syns = Hem. Andra appar har
 *   tangentbordet längs skärmens nederkant, också när skärmen ligger;
 * - Windows-knappen på hemmet gör ingenting. Tangenten går aldrig till appen;
 * - en app med '|mus' får pek som mus (pk_wl_set_mouse): svep = pekaren flyttas utan knapp,
 *   tryck (eller kort svep som står still på slutet) = vänsterklick, långt tryck eller två
 *   fingrar = högerklick, svep med två fingrar = drag; med '|mus=drag' som förr (svep = drag med
 *   vänster nere) och med '|mus=styr' som en styrplatta (pekaren hoppar inte till fingret, svep
 *   flyttar den relativt, tryck klickar där den står). Knappen hålls nere 100 ms vid ett klick. Ändras flaggan i listan
 *   gäller det direkt;
 * - en app med '|skala=N' får en appyta N gånger mindre och dess bild skalas upp N gånger
 *   (pk_wl_set_scale); ändras flaggan i listan gäller det direkt;
 * - när en app med '|ljud' startas (inte när en som redan kör visas) får pkspelare 'release' på
 *   audio_sock: den släpper ljudkortet och avslutar sig, så att libmpv och ffmpeg (~54 MB) går
 *   tillbaka. Skalet väntar inte på svaret; ett fel (ingen pkspelare) blir en rad på stderr;
 * - varje app som visas (inte en okänd) hamnar först i senast-listan (recent.h), som hemmet visar
 *   under 'Senast använda'. Med pk_app_set_recent_path läses listan vid start och sparas högst var
 *   recent_ms och i pk_app_finish; utan sökväg sparas inget;
 * - med cgroups (pk_app.cg) startas varje app i en egen cgroup (cgroup.h), och pk_app_freeze
 *   fryser dem när skärmen släcks, utom appar med '|bakgrund'. En klient som skalet inte startat
 *   fryses inte (en rad på stderr). En app som stängs tinas först;
 * - en app med '|autostart' startas dold när listan sätts (skalets start) eller får flaggan medan
 *   skalet kör: ingen laddare, och den visas inte när den mappar (utom om den ber om det, '|väck').
 *   Ett tryck på rutan visar den. Går den (dör, eller stängs med ×) startas den dold igen, högst en
 *   gång per autostart_ms räknat från förra starten (också en start från rutan). Den fryses som
 *   andra appar utan '|bakgrund', också när den startas om med skärmen av, och räknas som körande
 *   för '|vaken' (pk_app_awake).
 */
#ifndef PK_WL_APP_H
#define PK_WL_APP_H

#include <stdbool.h>

#include "applist.h"
#include "cgroup.h"
#include "recent.h"
#include "repaint.h"
#include "timelog.h"
#include "ui_bar.h"
#include "ui_load.h"
#include "ui_shell.h"
#include "wl_launch.h"
#include "wl_server.h"

#define PK_APP_LAUNCH_MS 5000
#define PK_APP_CLOSE_MS 3000
#define PK_APP_TERM_MS 2000
#define PK_APP_REMAP_MS 1000
#define PK_APP_FAIL_MS 3000
#define PK_APP_GROUP_MS 500 /* hur ofta en grupp vars första process gått prövas */
#define PK_APP_PING_MS 2000 /* första processen död: så länge klienten får vänta med sin pong */
#define PK_APP_AUTOSTART_MS 30000 /* '|autostart': högst en start per så lång tid */
#define PK_APP_MAX PK_HOME_TILES_MAX
#define PK_APP_UNKNOWN_NAME "okänd"
#define PK_APP_AUDIO_SOCK "/run/pkspelare.sock" /* pkspelare.socket (apps/musik) */

struct pk_app;

struct pk_app_entry {
	struct pk_app *a;
	bool used;
	bool unknown; /* klient som skalet inte startat: inget kommando, ingen process */
	bool foreign; /* … och kom via socketen: heter som sin titel eller sitt app_id (pk_wl_title_cb) */
	char name[PK_APP_NAME_MAX];
	char cmd[PK_APP_CMD_MAX];  /* "" = startas inte (okänd) */
	char icon[PK_APP_ICON_MAX]; /* som i listan; "" = ingen */
	char cat[PK_APP_CAT_MAX];   /* som i listan; "" = Övrigt */
	uint32_t color;
	bool landscape;           /* '|landscape' i applistan */
	bool portrait;            /* '|stående' i applistan */
	bool audio;               /* '|ljud' i applistan */
	uint8_t mouse;            /* '|mus' i applistan: enum pk_mouse */
	uint8_t mouse_arg;        /* '|mus=höjd', '|mus=N': mm ovanför fingret; '|mus=styr:F': F i tiondelar */
	int scale;                /* '|skala=N' i applistan, 0 = ingen */
	bool background;          /* '|bakgrund' i applistan: fryses inte när skärmen släcks */
	bool awake;               /* '|vaken' i applistan: ingen suspend medan den kör */
	bool wake;                /* '|väck' i applistan: får visa sig utan giltig token (wake.h) */
	bool no_kbd;              /* '|utantgb' i applistan: startar med tangentbordet dolt */
	bool autostart;           /* '|autostart' i applistan: startas dold, och igen när den gått */
	uint64_t started_us;      /* senaste starten (pk_now_us), 0 = ingen */
	bool link;                /* '|länk' i applistan: öppnar länkar (pk_app_open) */
	bool quiet;               /* '|tyst' i applistan: inga notiser överst (wake.h) */
	char open_url[PK_APP_URL_MAX]; /* startas med den här länken när den gått (pk_app_open), "" = ingen */
	bool kbd_hidden;          /* stående: tangentbordet dolt med Tgb, appytan går till nederkanten */
	bool text_input;          /* klienten har skapat ett zwp_text_input_v3 */
	char push[PK_APP_PUSH_MAX]; /* '|push=APPID' i applistan, "" = ingen */
	struct wl_client *client; /* ansluten klient, NULL = ingen */
	pid_t pid;                /* startad process (och processgrupp) som lever, 0 = ingen */
	bool reaped;              /* processen pid är skördad men dess grupp lever (group_ms) */
	bool launching;           /* startad, lever och har inte visat något än */
	int closing;              /* 0 = nej, 1 = close skickad, 2 = SIGTERM skickad */
	unsigned close_tap;       /* trycket (pk_app.tap) som stängde den, 0 = inget (pkctl close) */
	uint64_t ping_us;         /* processen pid dog med fönstret mappat: ping skickad då, ingen pong
				   * än (klienten kan vara död); 0 = ingen */
	bool in_cg;               /* startad i en egen cgroup (pk_app.cg) */
	bool frozen;              /* dess cgroup är fryst */
	struct wl_event_source *launch_timer, *close_timer, *group_timer, *start_timer;
};

struct pk_app {
	struct pk_ui *ui;
	struct pk_wl *wl;
	struct pk_timelog *log; /* NULL = ingen loggning */
	struct pk_repaint *rp;  /* får den visade appens commits (fönstret, statistiken); NULL = ingen */
	struct pk_app_entry e[PK_APP_MAX]; /* index = rutans index */
	int dev_rot;              /* plattans läge (pk_app_set_device_rot), kvartsvarv 0..3 */
	int last_land, last_port; /* senaste liggande (1, 3) och stående (0, 2) läge */
	bool hold_view;           /* vridningen väntar: ett byte pågår */
	/* Skärmen har vridits och hem, tangentbord, rad och laddare lagts ut för m: main lägger ut
	 * sina ytor (volymlisten, notisen, strömmenyn). NULL = inga. */
	void (*rot_cb)(void *data, const struct pk_metrics *m);
	void *rot_data;
	int cur;       /* visad app, -1 = hemmet */
	int pending;   /* startad app som visas när den mappar, -1 = ingen */
	int loading;   /* appen vars laddare visas, -1 = ingen */
	bool key_sent; /* tangenten i det pågående trycket gick till klienten */
	unsigned tap;  /* räknas upp vid varje DOWN (pk_app_touch), aldrig 0 */
	bool in_touch; /* inne i pk_app_touch */
	bool can_launch;
	struct pk_app_entry *adding; /* under launch: klienten som ansluter är den här appens */
	struct pk_launch_user user;
	const char *user_name; /* från pk_app_set_apps; ska leva lika länge som appen */
	int launch_ms, close_ms, term_ms, remap_ms, fail_ms, group_ms, ping_ms, autostart_ms; /* PK_APP_*_MS; tester kortar dem */
	struct wl_event_source *remap_timer; /* den visade har avkartats: Hem när den löper ut */
	const char *audio_sock; /* PK_APP_AUDIO_SOCK; NULL = skicka inget */
	struct pk_cgroup *cg;   /* apparnas cgroups, NULL = inga (fryses inte) */
	bool asleep;            /* skärmen är av (pk_app_freeze): laddarens ring står still */
	/* Ett dött barn som inte är någon app (pk_app_reap), NULL = inget */
	void (*reap_cb)(void *data, pid_t pid, int status);
	void *reap_data;
	struct pk_bar bar;      /* raden över appen (Windows-knappen) */
	struct pk_load load;    /* laddaren medan en app startar */
	struct wl_event_source *fail_timer; /* 'Kunde inte starta' visas: Hem när den löper ut */
	struct pk_recent recent;
	const char *recent_path; /* NULL = sparas inte */
	int recent_ms;           /* PK_RECENT_SAVE_MS; tester kortar den */
	struct wl_event_source *recent_timer;
	bool recent_armed;
};

enum pk_app_meta { PK_APP_META_NONE, PK_APP_META_BAR, PK_APP_META_HOME };

/* Allokera app-ytan, skicka configure och sätt callbacks i ui och wl. -1 vid fel. */
int pk_app_init(struct pk_app *a, struct pk_ui *ui, struct pk_wl *wl, struct pk_timelog *log);
/*
 * Apparna på hemmet (före start, inga appar kör): så många som ryms får en ruta, resten loggas.
 * user: som vem de startas (pk_launch_user). -1 om användaren inte går att använda; rutorna
 * finns då men startar inget.
 */
int pk_app_set_apps(struct pk_app *a, const struct pk_applist *l, const char *user);
/*
 * Byt listan medan apparna kör. En app som kör (klient, process, startar eller stängs) står kvar på
 * sin ruta: finns namnet i l får den listans färg, ikon och flaggor, och kommandot gäller vid nästa
 * start; finns det inte blir appen okänd och rutan tas bort när den gått. Övriga rutor får listans
 * resterande appar i ordning; en ruta vars namn, färg och ikon är oförändrade ritas inte om.
 */
void pk_app_update_apps(struct pk_app *a, const struct pk_applist *l);
/* Läs senast-listan från path (ska leva lika länge som appen) och spara den dit framöver. */
void pk_app_set_recent_path(struct pk_app *a, const char *path);
/* Genväg: en app med kommandot cmd (NULL eller "" = inga appar). */
int pk_app_set_command(struct pk_app *a, const char *cmd, const char *user);
/* Spara senast-listan om den ändrats, släpp timrarna och callbacks (före pk_wl_destroy). Startade
 * appar får leva vidare; de tappar sin server. */
void pk_app_finish(struct pk_app *a);
/* Skörda döda barn (SIGCHLD; anropas också före varje poll). Andras barn går till reap_cb. */
void pk_app_reap(struct pk_app *a);
/* 'release' till pkspelare på path, utan att vänta på svaret. */
void pk_app_release_audio(const char *path);
/* Starta app i om den inte kör (kör den, eller startar den redan: 0). show: visas när den mappar,
 * som efter ett tryck på rutan; annars i bakgrunden tills den visas. -1 om den inte gick att
 * starta (okänd, inget kommando, ingen användare, fork). */
int pk_app_start(struct pk_app *a, int i, bool show);
/* Öppna url i app i: kör den inte startas den med länken i kommandot (pk_applist_cmd) och visas
 * som efter ett tryck på rutan; kör den stängs den (pk_app_close) och startas med länken när den
 * gått. 0 = startad, 1 = stängs först, -1 = gick inte att starta. */
int pk_app_open(struct pk_app *a, int i, const char *url);
/* Visa app i (en ansluten klient), eller hemmet (-1). */
void pk_app_show(struct pk_app *a, int i);
/* Stäng app i: hemmet visas, close till klienten, sedan SIGTERM och SIGKILL om den dröjer. En app som
 * startar får SIGTERM direkt. */
void pk_app_close(struct pk_app *a, int i);
/* En pekhändelse från skärmen: raden över appen, klienten, annars gränssnittet. */
void pk_app_touch(struct pk_app *a, const struct pk_touch_event *ev);
/* Windows-knappen trycktes ned: visa raden (en app, eller en liggande apps laddare), gå Hem (raden
 * syns redan, eller en annan laddare) eller inget (hemmet). Vad som hände. */
enum pk_app_meta pk_app_meta(struct pk_app *a, uint64_t now_us);
/* Plattans läge q (kvartsvarv medurs som bilden vrids, orient.h): skärmen vrids för det som visas. */
void pk_app_set_device_rot(struct pk_app *a, int q);
/* Frys (skärmen av) eller tina alla appar som skalet startat i en cgroup, utom '|bakgrund'.
 * En app som startar fryses som de andra; dess laddare står kvar, med ringen stilla tills
 * skärmen tänds. Antalet frysta efteråt. */
int pk_app_freeze(struct pk_app *a, bool frozen);
/* Tina en app (wake från pkpush): den kör tills skärmen släcks nästa gång. */
void pk_app_thaw(struct pk_app *a, int i);
/* Namnet på en app med '|vaken' som kör (process eller klient), NULL = ingen (sleep.h: ops->hold). */
const char *pk_app_awake(const struct pk_app *a);
/* Klockan har gått: göm raden om dess tid är ute, och nästa steg i laddarens ring. */
void pk_app_tick(struct pk_app *a, uint64_t now_us);
/* När pk_app_tick ska köras härnäst, 0 = aldrig. */
uint64_t pk_app_deadline(const struct pk_app *a);

#endif
