/* Copyright (C)
* 2026 - MacHPSDR fork
*
* This program is free software; you can redistribute it and/or
* modify it under the terms of the GNU General Public License
* as published by the Free Software Foundation; either version 2
* of the License, or (at your option) any later version.
*
* This program is distributed in the hope that it will be useful,
* but WITHOUT ANY WARRANTY; without even the implied warranty of
* MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
* GNU General Public License for more details.
*/

/*
 * Configure -> QSO Log.  The network logger hears a QSO once, when the
 * auto-sequencer logs it; a logger that was not running then never gets it.
 * This page lists ft8_log.adi (the record of every QSO, kept whatever the
 * logger did), filtered by time and callsign, and sends the selected ones again
 * exactly as they went out the first time (QSO Logged + Logged ADIF).
 *
 * The list is read when the page is built and on Refresh -- the file is only
 * ever appended to, so nothing goes stale except the newest QSOs.
 */

#include <gtk/gtk.h>
#include <string.h>

#include "receiver.h"
#include "transmitter.h"
#include "wideband.h"
#include "discovered.h"
#include "adc.h"
#include "dac.h"
#include "radio.h"
#include "settings_ui.h"
#include "ft8_log_dialog.h"
#include "ft8_logbook.h"
#include "ft8_udp.h"
#include "log.h"

// Newest first; more than this many rows makes the page slow to build and no
// easier to read: narrow the filter instead.
#define LOG_MAX_ROWS 500

static const struct { const char *label; long seconds; } windows[] = {
  { "Last hour",     3600L },
  { "Last 24 hours", 24L * 3600 },
  { "Last 7 days",   7L * 24 * 3600 },
  { "Last 30 days",  30L * 24 * 3600 },
  { "All time",      0L },
};
#define DEFAULT_WINDOW 1

typedef struct {
  RADIO *radio;
  GtkWidget *window_dd, *search, *list, *count, *status, *dest, *resend;
  GPtrArray *entries;        // FT8_LOG_ENTRY*, file order, owned
  GHashTable *selected;      // FT8_LOG_ENTRY* set, points into entries
} LOG_PAGE;

static void page_free(gpointer p) {
  LOG_PAGE *pg = p;
  if (pg->entries) g_ptr_array_unref(pg->entries);
  if (pg->selected) g_hash_table_destroy(pg->selected);
  g_free(pg);
}

static void update_resend(LOG_PAGE *pg) {
  int n = (int)g_hash_table_size(pg->selected);
  char buf[96];
  snprintf(buf, sizeof(buf), i18n_tr("Resend selected (%d)"), n);
  (gtk_button_set_label)(GTK_BUTTON(pg->resend), buf);
  gtk_widget_set_sensitive(pg->resend, n > 0);
}

static void update_dest(LOG_PAGE *pg) {
  const char *d = ft8_udp_destination();
  char buf[256];
  if (d == NULL)
    snprintf(buf, sizeof(buf), "%s", i18n_tr("Logger: not set (FT8 page, Network Logging)"));
  else if (!pg->radio->ft8_log_udp)
    snprintf(buf, sizeof(buf), i18n_tr("Logger: %s (live sending is off; resend still works)"), d);
  else
    snprintf(buf, sizeof(buf), i18n_tr("Logger: %s"), d);
  (gtk_label_set_text)(GTK_LABEL(pg->dest), buf);
}

static void check_toggled(GtkCheckButton *b, gpointer data) {
  LOG_PAGE *pg = data;
  FT8_LOG_ENTRY *e = g_object_get_data(G_OBJECT(b), "entry");
  if (e == NULL) return;
  if (gtk_check_button_get_active(b)) g_hash_table_add(pg->selected, e);
  else g_hash_table_remove(pg->selected, e);
  update_resend(pg);
}

static GtkWidget *cell(const char *text, gboolean heading) {
  GtkWidget *l = (gtk_label_new)(text);
  gtk_widget_set_halign(l, GTK_ALIGN_START);
  if (heading) gtk_widget_add_css_class(l, "heading");
  return l;
}

static void format_time(time_t t, char *buf, size_t n) {
  if (t == 0) { g_strlcpy(buf, "—", n); return; }
  GDateTime *dt = g_date_time_new_from_unix_utc((gint64)t);
  if (dt == NULL) { g_strlcpy(buf, "—", n); return; }
  char *s = g_date_time_format(dt, "%Y-%m-%d %H:%M");
  g_strlcpy(buf, s ? s : "—", n);
  g_free(s);
  g_date_time_unref(dt);
}

static gboolean call_matches(const FT8_LOG_ENTRY *e, const char *needle) {
  if (needle == NULL || needle[0] == '\0') return TRUE;
  char *up = g_ascii_strup(needle, -1);
  gboolean m = strstr(e->call, g_strstrip(up)) != NULL;
  g_free(up);
  return m;
}

static void rebuild(LOG_PAGE *pg) {
  GtkWidget *c;
  while ((c = gtk_widget_get_first_child(pg->list)) != NULL)
    gtk_grid_remove(GTK_GRID(pg->list), c);

  static const char *heads[] = { "", "Date (UTC)", "Call", "Band", "MHz", "Mode",
                                 "Sent", "Rcvd", "Grid" };
  for (int i = 0; i < (int)G_N_ELEMENTS(heads); i++)
    gtk_grid_attach(GTK_GRID(pg->list), cell(i18n_tr(heads[i]), TRUE), i, 0, 1, 1);

  guint w = gtk_drop_down_get_selected(GTK_DROP_DOWN(pg->window_dd));
  long window = w < G_N_ELEMENTS(windows) ? windows[w].seconds : 0;
  const char *needle = gtk_editable_get_text(GTK_EDITABLE(pg->search));
  time_t now = time(NULL);

  int matching = 0, shown = 0;
  for (int i = (int)pg->entries->len - 1; i >= 0; i--) {   // newest first
    FT8_LOG_ENTRY *e = g_ptr_array_index(pg->entries, i);
    if (!ft8_logbook_in_window(e, now, window) || !call_matches(e, needle)) continue;
    matching++;
    if (shown >= LOG_MAX_ROWS) continue;
    int row = ++shown;

    GtkWidget *cb = gtk_check_button_new();
    g_object_set_data(G_OBJECT(cb), "entry", e);
    gtk_check_button_set_active(GTK_CHECK_BUTTON(cb), g_hash_table_contains(pg->selected, e));
    g_signal_connect(cb, "toggled", G_CALLBACK(check_toggled), pg);
    gtk_grid_attach(GTK_GRID(pg->list), cb, 0, row, 1, 1);

    char t[32], mhz[24] = "";
    format_time(e->time_on, t, sizeof(t));
    if (e->freq_hz > 0) g_ascii_formatd(mhz, sizeof(mhz), "%.6f", (double)e->freq_hz / 1.0e6);
    const char *band = e->band[0] ? e->band : "";
    char bandsat[32];
    if (e->sat_name[0]) { g_snprintf(bandsat, sizeof(bandsat), "%s %s", band, e->sat_name); band = bandsat; }
    const char *cols[] = { t, e->call, band, mhz, e->mode, e->rst_sent, e->rst_rcvd, e->grid };
    for (int k = 0; k < (int)G_N_ELEMENTS(cols); k++) {
      GtkWidget *l = cell(cols[k], FALSE);
      if (k == 1) gtk_label_set_selectable(GTK_LABEL(l), TRUE);
      gtk_grid_attach(GTK_GRID(pg->list), l, k + 1, row, 1, 1);
    }
  }

  char buf[200];
  if (matching > shown)
    snprintf(buf, sizeof(buf), i18n_tr("Showing the newest %d of %d matching QSOs (%d in the log)"),
             shown, matching, (int)pg->entries->len);
  else
    snprintf(buf, sizeof(buf), i18n_tr("%d matching QSOs (%d in the log)"),
             matching, (int)pg->entries->len);
  (gtk_label_set_text)(GTK_LABEL(pg->count), buf);
  update_resend(pg);
  update_dest(pg);
}

static void reload(LOG_PAGE *pg) {
  char *path = ft8_logbook_path();
  if (pg->entries) g_ptr_array_unref(pg->entries);
  g_hash_table_remove_all(pg->selected);   // its keys belong to the old array
  pg->entries = ft8_logbook_load(path);
  g_free(path);
  rebuild(pg);
}

static void filter_changed(GObject *o, GParamSpec *ps, gpointer data) {
  (void)o; (void)ps;
  rebuild(data);
}
static void search_changed(GtkSearchEntry *s, gpointer data) {
  (void)s;
  rebuild(data);
}
static void refresh_cb(GtkButton *b, gpointer data) {
  (void)b;
  LOG_PAGE *pg = data;
  reload(pg);
  (gtk_label_set_text)(GTK_LABEL(pg->status), "");
}

// Every row on screen, or none of them.
static void select_shown(LOG_PAGE *pg, gboolean on) {
  for (GtkWidget *c = gtk_widget_get_first_child(pg->list); c; c = gtk_widget_get_next_sibling(c))
    if (GTK_IS_CHECK_BUTTON(c)) gtk_check_button_set_active(GTK_CHECK_BUTTON(c), on);
}
static void select_all_cb(GtkButton *b, gpointer data) { (void)b; select_shown(data, TRUE); }
static void select_none_cb(GtkButton *b, gpointer data) {
  (void)b;
  LOG_PAGE *pg = data;
  select_shown(pg, FALSE);
  g_hash_table_remove_all(pg->selected);   // also the ones filtered out of view
  update_resend(pg);
}

static void resend_cb(GtkButton *b, gpointer data) {
  (void)b;
  LOG_PAGE *pg = data;
  const char *dest = ft8_udp_destination();
  char buf[256];
  if (dest == NULL) {
    (gtk_label_set_text)(GTK_LABEL(pg->status),
                         i18n_tr("Set the logger's host and port on the FT8 page first."));
    return;
  }
  // Oldest first, the order the logger would have heard them in.
  int ok = 0, failed = 0;
  for (guint i = 0; i < pg->entries->len; i++) {
    FT8_LOG_ENTRY *e = g_ptr_array_index(pg->entries, i);
    if (!g_hash_table_contains(pg->selected, e)) continue;
    WSJTX_QSO_INFO q;
    ft8_logbook_qso_info(e, pg->radio->station_call, pg->radio->station_grid, &q);
    if (ft8_udp_resend(&q, e->record)) ok++;
    else failed++;
  }
  dest = ft8_udp_destination();   // a static buffer: read it again for the text
  if (failed == 0)
    snprintf(buf, sizeof(buf), i18n_tr("Sent %d QSOs to %s."), ok, dest ? dest : "?");
  else
    snprintf(buf, sizeof(buf), i18n_tr("Sent %d, failed %d: cannot reach %s (see the log output)."),
             ok, failed, dest ? dest : "?");
  log_info("ft8-log: resent %d QSO(s), %d failed\n", ok, failed);
  (gtk_label_set_text)(GTK_LABEL(pg->status), buf);
  if (failed == 0) select_none_cb(NULL, pg);
}

GtkWidget *create_ft8_log_dialog(RADIO *r) {
  LOG_PAGE *pg = g_new0(LOG_PAGE, 1);
  pg->radio = r;
  pg->selected = g_hash_table_new(g_direct_hash, g_direct_equal);

  GtkWidget *frame = gtk_frame_new("QSO Log");
  GtkWidget *grid = gtk_grid_new();
  gtk_grid_set_column_spacing(GTK_GRID(grid), 5);
  gtk_grid_set_row_spacing(GTK_GRID(grid), 5);
  sui_style_group(grid);
  gtk_frame_set_child(GTK_FRAME(frame), grid);
  int row = 0;

  GtkWidget *info = gtk_label_new("Every QSO the FT8/FT4 auto-sequencer logged. A network logger hears a QSO\n"
                                  "only once, when it is logged: if the logger was not running then, select\n"
                                  "the QSO here and resend it.");
  gtk_widget_set_halign(info, GTK_ALIGN_START);
  gtk_widget_set_margin_bottom(info, 6);
  gtk_grid_attach(GTK_GRID(grid), info, 0, row++, 2, 1);

  char *path = ft8_logbook_path();
  GtkWidget *pathl = (gtk_label_new)(path);
  g_free(path);
  gtk_label_set_selectable(GTK_LABEL(pathl), TRUE);
  gtk_widget_set_halign(pathl, GTK_ALIGN_START);
  sui_label_desc(pathl);
  gtk_grid_attach(GTK_GRID(grid), pathl, 0, row++, 2, 1);

  pg->dest = (gtk_label_new)("");
  gtk_widget_set_halign(pg->dest, GTK_ALIGN_START);
  gtk_grid_attach(GTK_GRID(grid), pg->dest, 0, row++, 2, 1);

  // ---- filter row ----
  GtkWidget *frow = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
  gtk_box_append(GTK_BOX(frow), gtk_label_new("Show:"));
  const char *labels[G_N_ELEMENTS(windows) + 1];
  for (guint i = 0; i < G_N_ELEMENTS(windows); i++) labels[i] = windows[i].label;
  labels[G_N_ELEMENTS(windows)] = NULL;
  pg->window_dd = gtk_drop_down_new_from_strings(labels);
  gtk_drop_down_set_selected(GTK_DROP_DOWN(pg->window_dd), DEFAULT_WINDOW);
  gtk_box_append(GTK_BOX(frow), pg->window_dd);
  pg->search = gtk_search_entry_new();
  gtk_search_entry_set_placeholder_text(GTK_SEARCH_ENTRY(pg->search), "Callsign");
  gtk_editable_set_width_chars(GTK_EDITABLE(pg->search), 12);
  gtk_box_append(GTK_BOX(frow), pg->search);
  GtkWidget *refresh = gtk_button_new_with_label("Refresh");
  gtk_widget_set_tooltip_text(refresh, "Read the log file again, to list QSOs logged since this page opened");
  gtk_box_append(GTK_BOX(frow), refresh);
  gtk_grid_attach(GTK_GRID(grid), frow, 0, row++, 2, 1);

  pg->count = (gtk_label_new)("");
  gtk_widget_set_halign(pg->count, GTK_ALIGN_START);
  gtk_grid_attach(GTK_GRID(grid), pg->count, 0, row++, 2, 1);

  // ---- the list ----
  pg->list = gtk_grid_new();
  gtk_grid_set_column_spacing(GTK_GRID(pg->list), 14);
  gtk_grid_set_row_spacing(GTK_GRID(pg->list), 2);
  GtkWidget *sw = gtk_scrolled_window_new();
  gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(sw), GTK_POLICY_AUTOMATIC, GTK_POLICY_AUTOMATIC);
  gtk_scrolled_window_set_min_content_height(GTK_SCROLLED_WINDOW(sw), 340);
  gtk_scrolled_window_set_min_content_width(GTK_SCROLLED_WINDOW(sw), 640);
  gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(sw), pg->list);
  gtk_widget_set_hexpand(sw, TRUE);
  gtk_widget_set_vexpand(sw, TRUE);
  gtk_grid_attach(GTK_GRID(grid), sw, 0, row++, 2, 1);

  // ---- actions ----
  GtkWidget *arow = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
  GtkWidget *all = gtk_button_new_with_label("Select all");
  GtkWidget *none = gtk_button_new_with_label("Select none");
  pg->resend = (gtk_button_new_with_label)("");
  gtk_widget_set_tooltip_text(pg->resend,
      "Send the selected QSOs to the network logger again, as they went out when they were logged");
  gtk_box_append(GTK_BOX(arow), all);
  gtk_box_append(GTK_BOX(arow), none);
  gtk_box_append(GTK_BOX(arow), pg->resend);
  gtk_grid_attach(GTK_GRID(grid), arow, 0, row++, 2, 1);

  pg->status = (gtk_label_new)("");
  gtk_widget_set_halign(pg->status, GTK_ALIGN_START);
  gtk_label_set_wrap(GTK_LABEL(pg->status), TRUE);
  gtk_grid_attach(GTK_GRID(grid), pg->status, 0, row++, 2, 1);

  g_signal_connect(pg->window_dd, "notify::selected", G_CALLBACK(filter_changed), pg);
  g_signal_connect(pg->search, "search-changed", G_CALLBACK(search_changed), pg);
  g_signal_connect(refresh, "clicked", G_CALLBACK(refresh_cb), pg);
  g_signal_connect(all, "clicked", G_CALLBACK(select_all_cb), pg);
  g_signal_connect(none, "clicked", G_CALLBACK(select_none_cb), pg);
  g_signal_connect(pg->resend, "clicked", G_CALLBACK(resend_cb), pg);

  GtkWidget *vbox = gtk_box_new(GTK_ORIENTATION_VERTICAL, 10);
  gtk_box_append(GTK_BOX(vbox), frame);
  // The page owns the state every handler above points at.
  g_object_set_data_full(G_OBJECT(vbox), "ft8-log-page", pg, page_free);
  reload(pg);
  return vbox;
}
