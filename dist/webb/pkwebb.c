/* pkwebb: liten webbläsare för pekskal (GTK4 + WebKitGTK 6.0).
 * pkwebb [--kiosk] [URL]
 * Inställningar via miljön (för mätning):
 *   PKW_GPU=0|1        hårdvaruacceleration (compositing) av/på (standard 1)
 *   PKW_CACHE=viewer|doc|browser  WebKit-cachemodell (standard doc)
 *   PKW_MEM=MB         minnesgräns för webbprocessen (standard 300)
 *   PKW_NETMEM=MB      minnesgräns för nätprocessen (standard 80)
 *   PKW_MEDIA=0|1      video/ljud/MSE/WebAudio (standard 0)
 *   PKW_WEBGL=0|1      WebGL (standard 0)
 *   PKW_ZOOM=f         sidzoom (standard 1.5)
 *   PKW_UA=...         egen user agent (standard: mobil)
 *   PKW_DATA=dir       data/cache-katalog (standard ~/.cache/pkwebb)
 * Laddtid skrivs på stderr: "pkwebb: klar URL ms=N".
 */
#include <gtk/gtk.h>
#include <webkit/webkit.h>
#include <string.h>
#include <stdlib.h>

static WebKitWebView *view;
static GtkEntry *entry;
static gint64 t0;
static gboolean kiosk;

static int envi(const char *n, int d)
{
	const char *v = getenv(n);
	return v && *v ? atoi(v) : d;
}

static void load_text(const char *t)
{
	char *u;
	while (*t == ' ')
		t++;
	if (!*t)
		return;
	if (strstr(t, "://") || !strncmp(t, "about:", 6))
		u = g_strdup(t);
	else if (strchr(t, '.') && !strchr(t, ' '))
		u = g_strconcat("https://", t, NULL);
	else {
		char *q = g_uri_escape_string(t, NULL, FALSE);
		u = g_strconcat("https://html.duckduckgo.com/html/?q=", q, NULL);
		g_free(q);
	}
	t0 = g_get_monotonic_time();
	webkit_web_view_load_uri(view, u);
	g_free(u);
	gtk_widget_grab_focus(GTK_WIDGET(view));
}

static void on_activate_entry(GtkEntry *e, gpointer d)
{
	load_text(gtk_editable_get_text(GTK_EDITABLE(e)));
}

static void on_load(WebKitWebView *v, WebKitLoadEvent ev, gpointer d)
{
	const char *u = webkit_web_view_get_uri(v);
	if (ev == WEBKIT_LOAD_STARTED)
		t0 = g_get_monotonic_time();
	if (ev == WEBKIT_LOAD_COMMITTED && entry && !gtk_widget_has_focus(GTK_WIDGET(entry)))
		gtk_editable_set_text(GTK_EDITABLE(entry), u ? u : "");
	if (ev == WEBKIT_LOAD_FINISHED) {
		g_printerr("pkwebb: klar %s ms=%" G_GINT64_FORMAT "\n", u ? u : "?", (g_get_monotonic_time() - t0) / 1000);
		if (entry && !gtk_widget_has_focus(GTK_WIDGET(entry)))
			gtk_editable_set_text(GTK_EDITABLE(entry), u ? u : "");
	}
}

/* Nya fönster (target=_blank, window.open): öppna i samma vy. */
static GtkWidget *on_create(WebKitWebView *v, WebKitNavigationAction *a, gpointer d)
{
	WebKitURIRequest *r = webkit_navigation_action_get_request(a);
	webkit_web_view_load_uri(view, webkit_uri_request_get_uri(r));
	return NULL;
}

/* Webbprocessen dog (t.ex. minnesgränsen): ladda om. */
static void on_crash(WebKitWebView *v, WebKitWebProcessTerminationReason r, gpointer d)
{
	g_printerr("pkwebb: webbprocessen avslutades (%d), laddar om\n", r);
	webkit_web_view_reload(v);
}

/* Platsförfrågan m.m.: neka allt (inga konton, ingen spårning). */
static gboolean on_perm(WebKitWebView *v, WebKitPermissionRequest *r, gpointer d)
{
	webkit_permission_request_deny(r);
	return TRUE;
}

static gboolean on_key(GtkEventControllerKey *k, guint kv, guint kc, GdkModifierType m, gpointer d)
{
	if (kv == GDK_KEY_Escape || (kv == GDK_KEY_BackSpace && (m & GDK_ALT_MASK)) || kv == GDK_KEY_Back) {
		if (kv == GDK_KEY_Escape && entry && gtk_widget_has_focus(GTK_WIDGET(entry)))
			return FALSE;
		if (webkit_web_view_can_go_back(view))
			webkit_web_view_go_back(view);
		return TRUE;
	}
	if (kv == GDK_KEY_F5) {
		webkit_web_view_reload(view);
		return TRUE;
	}
	return FALSE;
}

static GtkWidget *button(const char *label, GCallback cb)
{
	GtkWidget *b = gtk_button_new_with_label(label);
	gtk_widget_set_size_request(b, 72, 56);
	gtk_widget_set_focusable(b, FALSE);
	g_signal_connect_swapped(b, "clicked", cb, NULL);
	return b;
}

/* PKW_FPS=1: skriv ritade bildrutor per sekund (GdkFrameClock after-paint) på stderr. */
static int frames;
static gint64 fps_t0;
static void on_paint(GdkFrameClock *fc, gpointer d)
{
	gint64 now = g_get_monotonic_time();
	frames++;
	if (now - fps_t0 >= 1000000) {
		g_printerr("pkwebb: fps=%.1f\n", frames * 1e6 / (now - fps_t0));
		frames = 0;
		fps_t0 = now;
	}
}
static void on_map(GtkWidget *w, gpointer d)
{
	fps_t0 = g_get_monotonic_time();
	g_signal_connect(gtk_widget_get_frame_clock(w), "after-paint", G_CALLBACK(on_paint), NULL);
}

static void go_back(void) { if (webkit_web_view_can_go_back(view)) webkit_web_view_go_back(view); }
static void go_fwd(void) { if (webkit_web_view_can_go_forward(view)) webkit_web_view_go_forward(view); }
static void reload(void) { webkit_web_view_reload(view); }

static void activate(GtkApplication *app, gpointer d)
{
	const char *start = d;
	const char *dir = getenv("PKW_DATA");
	char *base = dir ? g_strdup(dir) : g_build_filename(g_get_user_cache_dir(), "pkwebb", NULL);
	char *ddir = g_build_filename(base, "data", NULL), *cdir = g_build_filename(base, "cache", NULL);

	/* prefers-reduced-motion: reduce (sidornas oändliga animationer kostar CPU/GPU i vila) */
	if (!envi("PKW_ANIM", 0))
		g_object_set(gtk_settings_get_default(), "gtk-enable-animations", FALSE, NULL);

	WebKitMemoryPressureSettings *wm = webkit_memory_pressure_settings_new();
	webkit_memory_pressure_settings_set_memory_limit(wm, envi("PKW_MEM", 300));
	webkit_memory_pressure_settings_set_poll_interval(wm, 2.0);
	WebKitMemoryPressureSettings *nm = webkit_memory_pressure_settings_new();
	webkit_memory_pressure_settings_set_memory_limit(nm, envi("PKW_NETMEM", 80));
	webkit_network_session_set_memory_pressure_settings(nm);

	WebKitNetworkSession *ns = webkit_network_session_new(ddir, cdir);
	webkit_network_session_set_itp_enabled(ns, FALSE);
	WebKitWebContext *ctx = g_object_new(WEBKIT_TYPE_WEB_CONTEXT, "memory-pressure-settings", wm, NULL);
	const char *cm = getenv("PKW_CACHE");
	webkit_web_context_set_cache_model(ctx, cm && !strcmp(cm, "viewer") ? WEBKIT_CACHE_MODEL_DOCUMENT_VIEWER
					   : cm && !strcmp(cm, "browser") ? WEBKIT_CACHE_MODEL_WEB_BROWSER
									  : WEBKIT_CACHE_MODEL_DOCUMENT_BROWSER);
	webkit_web_context_set_spell_checking_enabled(ctx, FALSE);

	WebKitSettings *s = webkit_settings_new();
	int media = envi("PKW_MEDIA", 0);
	webkit_settings_set_enable_media(s, media);
	webkit_settings_set_enable_mediasource(s, media);
	webkit_settings_set_enable_media_stream(s, FALSE);
	webkit_settings_set_enable_webaudio(s, media);
	webkit_settings_set_enable_encrypted_media(s, FALSE);
	webkit_settings_set_enable_webgl(s, envi("PKW_WEBGL", 0));
	webkit_settings_set_enable_developer_extras(s, FALSE);
	webkit_settings_set_enable_page_cache(s, FALSE); /* back/forward-cache: håller hela sidor i minnet */
	webkit_settings_set_enable_smooth_scrolling(s, FALSE);
	webkit_settings_set_enable_back_forward_navigation_gestures(s, FALSE);
	webkit_settings_set_media_playback_requires_user_gesture(s, TRUE);
	webkit_settings_set_hardware_acceleration_policy(s, envi("PKW_GPU", 1) ? WEBKIT_HARDWARE_ACCELERATION_POLICY_ALWAYS
										: WEBKIT_HARDWARE_ACCELERATION_POLICY_NEVER);
	const char *ua = getenv("PKW_UA");
	webkit_settings_set_user_agent(s, ua ? ua : "Mozilla/5.0 (Linux; Android 14; Tablet) AppleWebKit/605.1.15 (KHTML, like Gecko) Version/18.0 Mobile Safari/605.1.15");

	view = g_object_new(WEBKIT_TYPE_WEB_VIEW, "network-session", ns, "web-context", ctx, "settings", s, NULL);
	const char *z = getenv("PKW_ZOOM");
	webkit_web_view_set_zoom_level(view, z ? g_ascii_strtod(z, NULL) : 1.5);
	g_signal_connect(view, "load-changed", G_CALLBACK(on_load), NULL);
	g_signal_connect(view, "create", G_CALLBACK(on_create), NULL);
	g_signal_connect(view, "web-process-terminated", G_CALLBACK(on_crash), NULL);
	g_signal_connect(view, "permission-request", G_CALLBACK(on_perm), NULL);
	gtk_widget_set_vexpand(GTK_WIDGET(view), TRUE);

	GtkWidget *win = gtk_application_window_new(app);
	gtk_window_set_title(GTK_WINDOW(win), "Webb");
	gtk_window_set_decorated(GTK_WINDOW(win), FALSE);
	GtkEventController *kc = gtk_event_controller_key_new();
	gtk_event_controller_set_propagation_phase(kc, GTK_PHASE_CAPTURE);
	g_signal_connect(kc, "key-pressed", G_CALLBACK(on_key), NULL);
	gtk_widget_add_controller(win, kc);

	GtkCssProvider *css = gtk_css_provider_new();
	gtk_css_provider_load_from_string(css, "entry, button { font-size: 22px; min-height: 56px; }");
	gtk_style_context_add_provider_for_display(gdk_display_get_default(), GTK_STYLE_PROVIDER(css), GTK_STYLE_PROVIDER_PRIORITY_APPLICATION);
	GtkWidget *box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
	if (!kiosk) {
		GtkWidget *bar = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 4);
		gtk_box_append(GTK_BOX(bar), button("◀", G_CALLBACK(go_back)));
		gtk_box_append(GTK_BOX(bar), button("▶", G_CALLBACK(go_fwd)));
		entry = GTK_ENTRY(gtk_entry_new());
		gtk_entry_set_input_purpose(entry, GTK_INPUT_PURPOSE_URL);
		gtk_entry_set_placeholder_text(entry, "Adress eller sökord");
		gtk_widget_set_hexpand(GTK_WIDGET(entry), TRUE);
		g_signal_connect(entry, "activate", G_CALLBACK(on_activate_entry), NULL);
		gtk_box_append(GTK_BOX(bar), GTK_WIDGET(entry));
		gtk_box_append(GTK_BOX(bar), button("⟳", G_CALLBACK(reload)));
		gtk_box_append(GTK_BOX(box), bar);
	}
	gtk_box_append(GTK_BOX(box), GTK_WIDGET(view));
	gtk_window_set_child(GTK_WINDOW(win), box);
	if (envi("PKW_FPS", 0))
		g_signal_connect(win, "map", G_CALLBACK(on_map), NULL);
	gtk_window_maximize(GTK_WINDOW(win));
	gtk_window_present(GTK_WINDOW(win));
	if (start && *start)
		load_text(start);
	else if (entry)
		gtk_widget_grab_focus(GTK_WIDGET(entry));
	g_free(base);
	g_free(ddir);
	g_free(cdir);
}

int main(int argc, char **argv)
{
	const char *url = NULL;
	for (int i = 1; i < argc; i++) {
		if (!strcmp(argv[i], "--kiosk"))
			kiosk = TRUE;
		else
			url = argv[i];
	}
	t0 = g_get_monotonic_time();
	GtkApplication *app = gtk_application_new(NULL, G_APPLICATION_NON_UNIQUE);
	g_signal_connect(app, "activate", G_CALLBACK(activate), (gpointer)url);
	char *a0[] = { argv[0], NULL };
	return g_application_run(G_APPLICATION(app), 1, a0);
}
