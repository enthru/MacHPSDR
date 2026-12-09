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
*
* You should have received a copy of the GNU General Public License
* along with this program; if not, write to the Free Software
* Foundation, Inc., 59 Temple Place - Suite 330, Boston, MA  02111-1307, USA.
*
*/

#include <math.h>
#include <string.h>
#include <gtk/gtk.h>

#include "discovered.h"
#include "adc.h"
#include "dac.h"
#include "receiver.h"
#include "transmitter.h"
#include "wideband.h"
#include "radio.h"
#include "main.h"

#include "ft8_decoder.h"
#include "ft8_qso.h"
#include "ft8_panel.h"
#include "ft8_waterfall.h"

// GTK4: GtkTreeView/GtkListStore/GtkTreeModelFilter are deprecated. The band-
// activity list is a GtkColumnView over a GListStore of Ft8Item GObjects, with a
// GtkFilterListModel for the "CQ only" view. Per-row styling (bold to-me,
// strikethrough worked-before, CQ message colour, new-DXCC row background) is
// applied in the cell bind via Pango attributes + CSS classes; the colours are
// the operator's (radio->ft8_col_*), loaded into one provider by ft8_load_css().
enum { VCOL_UTC, VCOL_DB, VCOL_DT, VCOL_FREQ, VCOL_MSG,
       VCOL_COUNTRY, VCOL_QRZ };                            // visible columns

#define MAX_ROWS 1000   // rolling band-activity cap

enum { HL_NONE, HL_NEW_DXCC, HL_NEW_BAND };

#define FT8_TYPE_ITEM (ft8_item_get_type())
G_DECLARE_FINAL_TYPE(Ft8Item, ft8_item, FT8, ITEM, GObject)
struct _Ft8Item {
  GObject parent_instance;
  char *utc, *dt, *msg, *country, *callde, *extra;
  int db, freq;
  int hl;                  // HL_NONE / HL_NEW_DXCC / HL_NEW_BAND
  gboolean tome, cq, b4;
};
G_DEFINE_TYPE(Ft8Item, ft8_item, G_TYPE_OBJECT)
static void ft8_item_finalize(GObject *o) {
  Ft8Item *it = FT8_ITEM(o);
  g_free(it->utc); g_free(it->dt); g_free(it->msg); g_free(it->country);
  g_free(it->callde); g_free(it->extra);
  G_OBJECT_CLASS(ft8_item_parent_class)->finalize(o);
}
static void ft8_item_class_init(Ft8ItemClass *k){ G_OBJECT_CLASS(k)->finalize = ft8_item_finalize; }
static void ft8_item_init(Ft8Item *it){ }

// Single live panel instance (only one FT8 panel ever exists at a time).
static GListStore        *store = NULL;
static GtkFilterListModel *filter_model = NULL;
static GtkFilter         *cq_filter = NULL;
static GtkSelectionModel *list_sel = NULL;   // no-selection wrapper for the view
static gboolean          cq_only = FALSE;
static GtkWidget    *view = NULL;
static GtkWidget    *status_label = NULL;
static GtkWidget    *dx_label = NULL;
static GtkWidget    *enable_btn = NULL;   // GtkToggleButton "Enable Tx"
static GtkWidget    *auto_chk = NULL;     // GtkCheckButton "Auto Seq"
static GtkWidget    *offset_spin = NULL;  // TX offset (Hz), synced to shift-click
static GtkWidget    *free_entry = NULL;   // free-text message entry
static GtkWidget    *txbtn[6] = { NULL };  // Tx1..Tx6 message buttons
static guint         refresh_id = 0;

static char          disp_utc[8] = "";     // last slot appended to the list
static int           disp_n = 0;           // how many of that slot's decodes went in

// ---- station config callbacks ----------------------------------------------
// Callsign and grid live in the FT8 configuration page (Configure -> FT8), not
// in this panel; only the operational TX offset/slot are adjusted live here.
static void offset_changed(GtkSpinButton *sb, gpointer data) {
  radio->ft8_tx_offset = gtk_spin_button_get_value_as_int(sb);
}
// Digital protocol selector: 0 = FT8 (15 s slot), 1 = FT4 (7.5 s slot).  The RX
// thread propagates this to the decoder each buffer; the encoder/QSO/reporters
// read radio->ft8_proto directly.  Also mirror the choice into radio->decode_mode
// so the bottom-bar decoder selector (the source of truth for which decoder runs)
// stays consistent — the panel is only shown while an FT8/FT4 decoder is active.
static void proto_changed(GtkDropDown *cb, GParamSpec *ps, gpointer data) {
  int p = (int)gtk_drop_down_get_selected(cb);
  if (p < 0) p = 0;
  radio->ft8_proto = p;
  radio->decode_mode = p ? DECODE_FT4 : DECODE_FT8;
}
static void slot_changed(GtkDropDown *cb, GParamSpec *ps, gpointer data) {
  radio->ft8_tx_even = (gtk_drop_down_get_selected(cb) == 0);
}
// Directed-CQ modifier: blank = plain CQ, else a region ("DX"/"EU"/…) or 3
// digits.  Keep only alnum, uppercased (the FT8 codec accepts 1-4 letters or
// exactly 3 digits after "CQ "); an unencodable value is surfaced at Tx time.
// GTK4 has no non-deprecated editable combo, so this is a plain GtkEntry.
static void cq_dir_changed(GtkEditable *cb, gpointer data) {
  const char *t = gtk_editable_get_text(cb);
  char clean[8]; int j = 0;
  if (t) for (const char *p = t; *p && j < 7; p++)
    if (g_ascii_isalnum(*p)) clean[j++] = g_ascii_toupper(*p);
  clean[j] = '\0';
  g_strlcpy(radio->ft8_cq_dir, clean, sizeof(radio->ft8_cq_dir));
}

// ---- TX buttons ------------------------------------------------------------
static void halt_clicked(GtkButton *b, gpointer data)  { ft8_qso_halt(); }
static void clear_clicked(GtkButton *b, gpointer data) { ft8_qso_clear(); }

static void tx_clicked(GtkButton *b, gpointer data) {
  ft8_qso_select_tx(GPOINTER_TO_INT(data));   // 1..6
}
static void enable_toggled(GtkToggleButton *t, gpointer data) {
  ft8_qso_set_tx_enabled(gtk_toggle_button_get_active(t));
}
static void auto_toggled(GtkCheckButton *t, gpointer data) {
  ft8_qso_set_auto(gtk_check_button_get_active(t));
}
static void free_send(GtkWidget *w, gpointer data) {
  if (free_entry) ft8_qso_send_free(gtk_editable_get_text(GTK_EDITABLE(free_entry)));
}
// CQ-only filter over the store.
static gboolean cq_match(gpointer item, gpointer data) {
  if (!cq_only) return TRUE;
  return ((Ft8Item *)item)->cq;
}
static void cqonly_toggled(GtkCheckButton *t, gpointer data) {
  cq_only = gtk_check_button_get_active(t);
  if (cq_filter) gtk_filter_changed(cq_filter, GTK_FILTER_CHANGE_DIFFERENT);
}
static void erase_each_toggled(GtkCheckButton *t, gpointer data) {
  radio->ft8_erase_each = gtk_check_button_get_active(t);
}
static void erase_clicked(GtkButton *b, gpointer data) {
  if (store) g_list_store_remove_all(store);
  // The decoder keeps the last non-empty slot's decodes until a NEW slot decodes
  // (so the compact bottom-bar readout doesn't blank every ~2 s).  If we reset
  // disp_utc to empty here, refresh() would see that retained batch as "new"
  // (its utc != "") and immediately re-append the stations we just cleared.
  // Instead, stamp disp_utc with the current batch's label so only a genuinely
  // new slot re-populates the list; the top block stays clean until then.
  FT8_DECODE tmp[64];
  char utc[8] = "";
  disp_n = ft8_decoder_get_decodes(tmp, 64, utc);
  snprintf(disp_utc, sizeof(disp_utc), "%s", utc);
}

void ft8_color_set(char dst[8], const char *src, const char *fallback) {
  GdkRGBA c;
  if (src == NULL || !gdk_rgba_parse(&c, src)) gdk_rgba_parse(&c, fallback);
  snprintf(dst, 8, "#%02x%02x%02x", (int)lround(c.red * 255.0),
           (int)lround(c.green * 255.0), (int)lround(c.blue * 255.0));
}

// One display-wide provider for the decode list: row metrics and the operator's
// colours. Reloaded in place when a colour changes, so the open list repaints.
// The colour rules name columnview.ft8-activity so they outrank css.c's
// ".decode-panel label" text colour; the highlight rules come after the CQ one,
// so a highlighted row takes its own text colours, never CQ-green-on-gold.
static GtkCssProvider *ft8_css = NULL;

static void ft8_load_css(void) {
  if (ft8_css == NULL) {
    ft8_css = gtk_css_provider_new();
    gtk_style_context_add_provider_for_display(gdk_display_get_default(),
        GTK_STYLE_PROVIDER(ft8_css), GTK_STYLE_PROVIDER_PRIORITY_APPLICATION);
  }
  char cq[8], dxcc[8], band[8], text[8], hlcq[8];
  ft8_color_set(cq,   radio ? radio->ft8_col_cq       : NULL, FT8_COL_CQ_DEFAULT);
  ft8_color_set(dxcc, radio ? radio->ft8_col_new_dxcc : NULL, FT8_COL_NEW_DXCC_DEFAULT);
  ft8_color_set(band, radio ? radio->ft8_col_new_band : NULL, FT8_COL_NEW_BAND_DEFAULT);
  ft8_color_set(text, radio ? radio->ft8_col_hl_text  : NULL, FT8_COL_HL_TEXT_DEFAULT);
  ft8_color_set(hlcq, radio ? radio->ft8_col_hl_cq    : NULL, FT8_COL_HL_CQ_DEFAULT);
  char *css = g_strdup_printf(
      // Compact the activity list: GTK4's theme gives columnview rows/cells a
      // tall min-height + padding, which spreads the decoded-station rows far
      // apart. Scope tight metrics to this view only via the .ft8-activity class.
      "columnview.ft8-activity row{min-height:0;}"
      // A highlight is the LABEL's background, so the cell's side padding would
      // cut a row into stripes; the label carries that padding instead.
      " columnview.ft8-activity cell{min-height:0;padding:0px;}"
      " columnview.ft8-activity label{margin:0px;padding:0px 6px;}"
      " columnview.ft8-activity label.ft8-cq{color:%s;}"
      " columnview.ft8-activity label.ft8-new-dxcc{background-color:%s;color:%s;}"
      " columnview.ft8-activity label.ft8-new-band{background-color:%s;color:%s;}"
      " columnview.ft8-activity label.ft8-new-dxcc.ft8-cq,"
      " columnview.ft8-activity label.ft8-new-band.ft8-cq{color:%s;}"
      // The QRZ link keeps css.c's palette colour, except on a highlight.
      " columnview.ft8-activity label.ft8-new-dxcc link,"
      " columnview.ft8-activity label.ft8-new-band link{color:%s;}",
      cq, dxcc, text, band, text, hlcq, text);
  gtk_css_provider_load_from_string(ft8_css, css);
  g_free(css);
}

void ft8_panel_colors_changed(void) {
  if (ft8_css) ft8_load_css();   // nothing to repaint until a panel is built
}

// Cell factory: a left-aligned, cell-filling label; the bind applies the text
// and the per-row styling (bold/strikethrough + CQ / new-DXCC CSS classes).
static void ft8_setup(GtkSignalListItemFactory *f, GtkListItem *li, gpointer u) {
  GtkWidget *lbl = gtk_label_new(NULL);
  gtk_label_set_xalign(GTK_LABEL(lbl), 0.0);
  gtk_widget_set_hexpand(lbl, TRUE);
  gtk_list_item_set_child(li, lbl);
}
static void ft8_bind(GtkSignalListItemFactory *f, GtkListItem *li, gpointer u) {
  int vc = GPOINTER_TO_INT(u);
  Ft8Item *it = gtk_list_item_get_item(li);
  GtkWidget *lbl = gtk_list_item_get_child(li);
  char buf[64];
  const char *text = "";
  switch (vc) {
    case VCOL_UTC:  text = it->utc ? it->utc : "";                    break;
    case VCOL_DB:   snprintf(buf, sizeof buf, "%d", it->db);  text = buf; break;
    case VCOL_DT:   text = it->dt ? it->dt : "";                      break;
    case VCOL_FREQ: snprintf(buf, sizeof buf, "%d", it->freq); text = buf; break;
    case VCOL_MSG:  text = it->msg ? it->msg : "";                    break;
    case VCOL_COUNTRY: text = it->country ? it->country : "";         break;
    case VCOL_QRZ:  break;   // markup, below
  }
  if (vc == VCOL_QRZ) {
    // The caller as a link to its QRZ.com page. A hashed call arrives as
    // <CALL>; the brackets are not part of it. GtkLabel opens the link itself.
    char call[24]; int j = 0;
    for (const char *p = it->callde ? it->callde : ""; *p && j < (int)sizeof(call) - 1; p++)
      if (*p != '<' && *p != '>') call[j++] = *p;
    call[j] = '\0';
    if (call[0]) {
      char *esc = g_uri_escape_string(call, "/", FALSE);
      char *mk = g_markup_printf_escaped("<a href=\"https://www.qrz.com/db/%s\">%s</a>", esc, call);
      gtk_label_set_markup(GTK_LABEL(lbl), mk);
      g_free(mk); g_free(esc);
    } else {
      gtk_label_set_text(GTK_LABEL(lbl), "");
    }
  } else {
    gtk_label_set_text(GTK_LABEL(lbl), text);
  }

  // Pango attributes: bold (to-me), strikethrough (worked-before).
  PangoAttrList *al = pango_attr_list_new();
  if (it->tome) pango_attr_list_insert(al, pango_attr_weight_new(PANGO_WEIGHT_BOLD));
  if (it->b4)   pango_attr_list_insert(al, pango_attr_strikethrough_new(TRUE));
  gtk_label_set_attributes(GTK_LABEL(lbl), al);
  pango_attr_list_unref(al);

  // Colours are CSS (ft8_load_css): CQ message text, and the new-DXCC row
  // background -- one colour for an entity never worked, one for new on this band.
  gtk_widget_remove_css_class(lbl, "ft8-cq");
  gtk_widget_remove_css_class(lbl, "ft8-new-dxcc");
  gtk_widget_remove_css_class(lbl, "ft8-new-band");
  if (vc == VCOL_MSG && it->cq) gtk_widget_add_css_class(lbl, "ft8-cq");
  if (it->hl == HL_NEW_DXCC) gtk_widget_add_css_class(lbl, "ft8-new-dxcc");
  if (it->hl == HL_NEW_BAND) gtk_widget_add_css_class(lbl, "ft8-new-band");

  // Country tooltip (from cty.dat), shown on any cell of the row.
  gtk_widget_set_tooltip_text(lbl, (it->country && it->country[0]) ? it->country : NULL);
}
static GtkColumnViewColumn *ft8_col(const char *title, int vc) {
  GtkListItemFactory *f = gtk_signal_list_item_factory_new();
  g_signal_connect(f, "setup", G_CALLBACK(ft8_setup), NULL);
  g_signal_connect(f, "bind",  G_CALLBACK(ft8_bind), GINT_TO_POINTER(vc));
  return gtk_column_view_column_new(title, f);
}

// Double-click a decode row: work that station. pos indexes the view's model.
static void row_activated(GtkColumnView *cv, guint pos, gpointer data) {
  Ft8Item *it = g_list_model_get_item(G_LIST_MODEL(list_sel), pos);   // owned
  if (it != NULL && it->callde && it->callde[0]) {
    FT8_DECODE d;
    memset(&d, 0, sizeof(d));
    snprintf(d.call_de, sizeof(d.call_de), "%s", it->callde);
    snprintf(d.extra, sizeof(d.extra), "%s", it->extra ? it->extra : "");
    snprintf(d.utc, sizeof(d.utc), "%s", it->utc ? it->utc : "");
    ft8_qso_answer(&d);
  }
  if (it) g_object_unref(it);
}

// ---- periodic refresh ------------------------------------------------------
static gboolean refresh(gpointer data) {
  FT8_DECODE d[64];
  char utc[8] = "";
  int n = ft8_decoder_get_decodes(d, 64, utc);

  // Append each slot's decodes to a rolling band-activity list.  The decoder's
  // list GROWS within a slot (the decode windows overlap, so a station can turn
  // up in a later one), so what is new is the entries past the count we last
  // took — appending on a change of utc alone would drop the late arrivals.
  int first = (strcmp(utc, disp_utc) == 0) ? disp_n : 0;
  if (n > first && utc[0]) {
    // "Erase each slot": press Erase at the moment a NEW slot's first decodes
    // arrive, not at the slot boundary -- the list then always shows the
    // latest complete-so-far slot and never sits empty while it is decoded.
    if (first == 0 && radio->ft8_erase_each) g_list_store_remove_all(store);
    snprintf(disp_utc, sizeof(disp_utc), "%s", utc);
    disp_n = n;

    const char *mycall = radio->station_call;
    long long dial = (radio && radio->active_receiver) ? receiver_tuned_frequency(radio->active_receiver) : 0;
    for (int i = first; i < n; i++) {
      gboolean tome = mycall[0] && d[i].call_to[0] &&
                      g_ascii_strcasecmp(d[i].call_to, mycall) == 0;
      gboolean iscq = strncmp(d[i].call_to, "CQ", 2) == 0;
      gboolean b4 = d[i].call_de[0] && ft8_qso_worked(d[i].call_de);
      // Two-level "new one" highlight: a brand-new DXCC (any band), and a
      // country worked elsewhere but new on THIS band.
      gboolean new_ever = d[i].call_de[0] && ft8_qso_new_dxcc(d[i].call_de);
      gboolean new_band = d[i].call_de[0] && !new_ever &&
                          ft8_qso_new_dxcc_band(d[i].call_de, dial);
      const char *country = d[i].call_de[0] ? ft8_qso_country(d[i].call_de) : NULL;
      char dt[8];
      snprintf(dt, sizeof(dt), "%+.1f", d[i].dt);
      Ft8Item *it = g_object_new(FT8_TYPE_ITEM, NULL);
      it->utc     = g_strdup(d[i].utc);
      it->db      = (int)d[i].snr;
      it->dt      = g_strdup(dt);
      it->freq    = (int)d[i].freq;
      it->msg     = g_strdup(d[i].text);
      it->tome    = tome;
      it->cq      = iscq;
      it->b4      = b4;
      it->hl      = new_ever ? HL_NEW_DXCC : (new_band ? HL_NEW_BAND : HL_NONE);
      it->country = g_strdup(country ? country : "");
      it->callde  = g_strdup(d[i].call_de);
      it->extra   = g_strdup(d[i].extra);
      g_list_store_append(store, it);
      g_object_unref(it);
    }
    // Cap the history: drop the oldest rows from the top.
    while (g_list_model_get_n_items(G_LIST_MODEL(store)) > MAX_ROWS)
      g_list_store_remove(store, 0);
    // Keep the newest decode in view (count in the model the view shows).
    guint vis = g_list_model_get_n_items(G_LIST_MODEL(list_sel));
    if (vis > 0)
      gtk_column_view_scroll_to(GTK_COLUMN_VIEW(view), vis - 1, NULL,
                                GTK_LIST_SCROLL_NONE, NULL);
  }

  // Tx1..Tx6 message buttons: labels, availability, and active highlight.
  char msgs[6][32];
  int active = ft8_qso_messages(msgs);
  for (int i = 0; i < 6; i++) {
    if (!txbtn[i]) continue;
    char lbl[40];
    snprintf(lbl, sizeof(lbl), "Tx%d  %s", i + 1, msgs[i][0] ? msgs[i] : "—");
    gtk_button_set_label(GTK_BUTTON(txbtn[i]), lbl);
    gtk_widget_set_sensitive(txbtn[i], msgs[i][0] != '\0');
    if (i + 1 == active) gtk_widget_add_css_class(txbtn[i], "suggested-action");
    else                 gtk_widget_remove_css_class(txbtn[i], "suggested-action");
  }

  // Sync the toggles from the engine without re-entering their handlers.
  if (enable_btn) {
    // Tx needs both identity fields (Configure -> FT8); grey the toggle out and
    // explain why until they're set, matching WSJT-X's "no call, no Tx" rule.
    gboolean ready = radio->station_call[0] && radio->station_grid[0];
    gtk_widget_set_sensitive(enable_btn, ready);
    gtk_widget_set_tooltip_text(enable_btn,
        ready ? "Transmit the queued message each of our slots; with no QSO "
                "under way it starts calling CQ"
              : "Set your callsign and grid in Configure \342\206\222 FT8");
    gboolean en = ft8_qso_tx_enabled();
    g_signal_handlers_block_by_func(enable_btn, (gpointer)enable_toggled, NULL);
    gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(enable_btn), en);
    g_signal_handlers_unblock_by_func(enable_btn, (gpointer)enable_toggled, NULL);
    // Red only while armed; a plain grey button when Tx is off, so the state
    // is obvious at a glance.
    if (en) gtk_widget_add_css_class(enable_btn, "destructive-action");
    else    gtk_widget_remove_css_class(enable_btn, "destructive-action");
  }
  if (auto_chk) {
    g_signal_handlers_block_by_func(auto_chk, (gpointer)auto_toggled, NULL);
    gtk_check_button_set_active(GTK_CHECK_BUTTON(auto_chk), ft8_qso_auto());
    g_signal_handlers_unblock_by_func(auto_chk, (gpointer)auto_toggled, NULL);
  }
  if (offset_spin) {   // reflect shift-click changes made on the panadapter
    if (gtk_spin_button_get_value_as_int(GTK_SPIN_BUTTON(offset_spin)) != radio->ft8_tx_offset) {
      g_signal_handlers_block_by_func(offset_spin, (gpointer)offset_changed, NULL);
      gtk_spin_button_set_value(GTK_SPIN_BUTTON(offset_spin), radio->ft8_tx_offset);
      g_signal_handlers_unblock_by_func(offset_spin, (gpointer)offset_changed, NULL);
    }
  }
  if (dx_label) {
    const char *dx = ft8_qso_dx_call();
    char buf[32];
    snprintf(buf, sizeof(buf), "DX: %s", (dx && dx[0]) ? dx : "—");
    gtk_label_set_text(GTK_LABEL(dx_label), buf);
  }
  if (status_label) {
    char buf[128];
    snprintf(buf, sizeof(buf), "Status: %s", ft8_qso_status());
    gtk_label_set_text(GTK_LABEL(status_label), buf);
  }
  return G_SOURCE_CONTINUE;
}

static void on_destroy(GtkWidget *w, gpointer data) {
  if (refresh_id) { g_source_remove(refresh_id); refresh_id = 0; }
  store = NULL; filter_model = NULL; cq_filter = NULL; list_sel = NULL;
  view = NULL; status_label = NULL; dx_label = NULL;
  enable_btn = NULL; auto_chk = NULL; offset_spin = NULL; free_entry = NULL;
  for (int i = 0; i < 6; i++) txbtn[i] = NULL;
  disp_utc[0] = '\0';
  disp_n = 0;
}

// ---- construction ----------------------------------------------------------
GtkWidget *ft8_panel_create(void) {
  GtkWidget *box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 2);
  gtk_widget_set_name(box, "ft8-panel");
  // The panel is stock GTK widgets, which paint themselves from the platform
  // theme rather than the skin -- see the .decode-panel block in css.c.
  gtk_widget_add_css_class(box, "decode-panel");
  // Breathing room so the rows don't sit flush against the panel edges.
  gtk_widget_set_margin_start(box, 8);
  gtk_widget_set_margin_end(box, 6);
  gtk_widget_set_margin_top(box, 4);
  gtk_widget_set_margin_bottom(box, 4);

  // --- operational config row (callsign/grid live in Configure -> FT8) ---
  GtkWidget *cfg = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 4);

  // Protocol selector (FT8 / FT4) — leftmost, beside the TX frequency controls.
  const char *proto_opts[] = {"FT8","FT4",NULL};
  GtkWidget *mode = gtk_drop_down_new_from_strings(proto_opts);
  gtk_drop_down_set_selected(GTK_DROP_DOWN(mode), radio->ft8_proto ? 1 : 0);
  gtk_widget_set_tooltip_text(mode, "Digital protocol: FT8 (15 s) or FT4 (7.5 s)");
  g_signal_connect(mode, "notify::selected", G_CALLBACK(proto_changed), NULL);
  gtk_box_append(GTK_BOX(cfg),mode);

  gtk_box_append(GTK_BOX(cfg),gtk_label_new("Tx Hz"));
  offset_spin = gtk_spin_button_new_with_range(200, 2800, 1);
  gtk_spin_button_set_value(GTK_SPIN_BUTTON(offset_spin), radio->ft8_tx_offset);
  g_signal_connect(offset_spin, "value-changed", G_CALLBACK(offset_changed), NULL);
  gtk_box_append(GTK_BOX(cfg),offset_spin);

  const char *slot_opts[] = {"Even","Odd",NULL};
  GtkWidget *slot = gtk_drop_down_new_from_strings(slot_opts);
  gtk_drop_down_set_selected(GTK_DROP_DOWN(slot), radio->ft8_tx_even ? 0 : 1);
  g_signal_connect(slot, "notify::selected", G_CALLBACK(slot_changed), NULL);
  gtk_box_append(GTK_BOX(cfg),slot);

  // Directed CQ: blank = plain CQ, or pick/type a region (DX/EU/NA/…) or 3 digits.
  gtk_box_append(GTK_BOX(cfg),gtk_label_new("CQ"));
  GtkWidget *cqdir = gtk_entry_new();
  gtk_editable_set_width_chars(GTK_EDITABLE(cqdir), 4);
  gtk_entry_set_max_length(GTK_ENTRY(cqdir), sizeof(radio->ft8_cq_dir) - 1);
  gtk_entry_set_placeholder_text(GTK_ENTRY(cqdir), "CQ");
  gtk_editable_set_text(GTK_EDITABLE(cqdir), radio->ft8_cq_dir);
  gtk_widget_set_tooltip_text(cqdir,
      "Directed CQ: blank = CQ; a region (DX/EU/NA/SA/AS/AF/OC) or 3 digits");
  g_signal_connect(cqdir, "changed", G_CALLBACK(cq_dir_changed), NULL);
  gtk_box_append(GTK_BOX(cfg),cqdir);

  gtk_box_append(GTK_BOX(box),cfg);

  // (The FT8 band waterfall is placed to the RIGHT of the main RX spectrum, not
  // in this panel — see receiver_ft8_waterfall_sync().)

  // --- decode list ---
  ft8_load_css();
  store = g_list_store_new(FT8_TYPE_ITEM);
  cq_filter = GTK_FILTER(gtk_custom_filter_new(cq_match, NULL, NULL));
  filter_model = gtk_filter_list_model_new(G_LIST_MODEL(store), cq_filter);  // takes store+filter
  list_sel = GTK_SELECTION_MODEL(gtk_no_selection_new(G_LIST_MODEL(filter_model)));  // takes filter_model
  view = gtk_column_view_new(list_sel);   // takes list_sel
  gtk_widget_add_css_class(view, "ft8-activity");  // scope the compact-row CSS
  g_signal_connect(view, "activate", G_CALLBACK(row_activated), NULL);

  gtk_column_view_append_column(GTK_COLUMN_VIEW(view), ft8_col("UTC",     VCOL_UTC));
  gtk_column_view_append_column(GTK_COLUMN_VIEW(view), ft8_col("dB",      VCOL_DB));
  gtk_column_view_append_column(GTK_COLUMN_VIEW(view), ft8_col("DT",      VCOL_DT));
  gtk_column_view_append_column(GTK_COLUMN_VIEW(view), ft8_col("Hz",      VCOL_FREQ));
  gtk_column_view_append_column(GTK_COLUMN_VIEW(view), ft8_col("Message", VCOL_MSG));
  gtk_column_view_append_column(GTK_COLUMN_VIEW(view), ft8_col("Country", VCOL_COUNTRY));
  gtk_column_view_append_column(GTK_COLUMN_VIEW(view), ft8_col("QRZ",     VCOL_QRZ));

  GtkWidget *scroll = gtk_scrolled_window_new();
  gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(scroll),
                                 GTK_POLICY_AUTOMATIC, GTK_POLICY_AUTOMATIC);
  // Keep the list's minimum small so the GTK4 paned can shrink the panel and
  // leave the RF spectrum above it a usable height (it still expands via
  // vexpand when the pane is tall).
  gtk_scrolled_window_set_min_content_height(GTK_SCROLLED_WINDOW(scroll), 80);
  gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(scroll), view);

  // --- Tx1..Tx6 message buttons (double-click a decode fills the DX call) ---
  GtkWidget *txbox = gtk_box_new(GTK_ORIENTATION_VERTICAL, 1);
  for (int i = 0; i < 6; i++) {
    txbtn[i] = gtk_button_new_with_label("—");
    gtk_widget_set_halign(gtk_button_get_child(GTK_BUTTON(txbtn[i])), GTK_ALIGN_START);
    g_signal_connect(txbtn[i], "clicked", G_CALLBACK(tx_clicked), GINT_TO_POINTER(i + 1));
    gtk_box_append(GTK_BOX(txbox),txbtn[i]);
  }

  // --- main row: Tx message column on the left, band-activity list on the right ---
  GtkWidget *mainrow = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
  gtk_box_append(GTK_BOX(mainrow),txbox);
  gtk_box_append(GTK_BOX(mainrow),scroll); gtk_widget_set_hexpand(scroll,TRUE); gtk_widget_set_vexpand(scroll,TRUE);
  gtk_box_append(GTK_BOX(box),mainrow); gtk_widget_set_hexpand(mainrow,TRUE); gtk_widget_set_vexpand(mainrow,TRUE);

  // --- TX controls + status ---
  GtkWidget *ctl = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 4);
  enable_btn = gtk_toggle_button_new_with_label("Enable Tx");
  // The red "destructive-action" class is applied only while Tx is armed (see
  // refresh()); off, it stays a neutral grey toggle.
  g_signal_connect(enable_btn, "toggled", G_CALLBACK(enable_toggled), NULL);
  gtk_box_append(GTK_BOX(ctl),enable_btn);
  auto_chk = gtk_check_button_new_with_label("Auto Seq");
  gtk_check_button_set_active(GTK_CHECK_BUTTON(auto_chk), ft8_qso_auto());
  g_signal_connect(auto_chk, "toggled", G_CALLBACK(auto_toggled), NULL);
  gtk_box_append(GTK_BOX(ctl),auto_chk);
  GtkWidget *cqchk = gtk_check_button_new_with_label("CQ only");
  g_signal_connect(cqchk, "toggled", G_CALLBACK(cqonly_toggled), NULL);
  gtk_box_append(GTK_BOX(ctl),cqchk);
  GtkWidget *erase = gtk_button_new_with_label("Erase");
  g_signal_connect(erase, "clicked", G_CALLBACK(erase_clicked), NULL);
  gtk_box_append(GTK_BOX(ctl),erase);
  GtkWidget *erase_each = gtk_check_button_new_with_label("Erase each slot");
  gtk_check_button_set_active(GTK_CHECK_BUTTON(erase_each), radio->ft8_erase_each);
  gtk_widget_set_tooltip_text(erase_each,
    "Erase the list every slot: when a new slot's first decodes arrive the "
    "previous slot's rows go, so the list shows only the latest slot");
  g_signal_connect(erase_each, "toggled", G_CALLBACK(erase_each_toggled), NULL);
  gtk_box_append(GTK_BOX(ctl),erase_each);
  GtkWidget *halt = gtk_button_new_with_label("Halt Tx");
  g_signal_connect(halt, "clicked", G_CALLBACK(halt_clicked), NULL);
  gtk_box_append(GTK_BOX(ctl),halt);
  GtkWidget *clear = gtk_button_new_with_label("Clear DX");
  gtk_widget_set_tooltip_text(clear,
    "Stop transmitting and forget the DX station: Tx1–Tx5 go blank and the "
    "QSO sequence starts over (Halt Tx keeps the station so you can resume)");
  g_signal_connect(clear, "clicked", G_CALLBACK(clear_clicked), NULL);
  gtk_box_append(GTK_BOX(ctl),clear);
  dx_label = gtk_label_new("DX: —");
  gtk_box_append(GTK_BOX(ctl),dx_label);
  gtk_box_append(GTK_BOX(box),ctl);

  // --- free-text message row ---
  GtkWidget *frow = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 4);
  free_entry = gtk_entry_new();
  gtk_entry_set_max_length(GTK_ENTRY(free_entry), 13);
  gtk_entry_set_placeholder_text(GTK_ENTRY(free_entry), "free text (≤13)");
  g_signal_connect(free_entry, "activate", G_CALLBACK(free_send), NULL);
  gtk_box_append(GTK_BOX(frow),free_entry); gtk_widget_set_hexpand(free_entry,TRUE); gtk_widget_set_vexpand(free_entry,TRUE);
  GtkWidget *freebtn = gtk_button_new_with_label("Send Free");
  g_signal_connect(freebtn, "clicked", G_CALLBACK(free_send), NULL);
  gtk_box_append(GTK_BOX(frow),freebtn);
  gtk_box_append(GTK_BOX(box),frow);

  status_label = gtk_label_new("Status: Idle");
  gtk_widget_set_halign(status_label, GTK_ALIGN_START);
  gtk_box_append(GTK_BOX(box),status_label);

  g_signal_connect(box, "destroy", G_CALLBACK(on_destroy), NULL);
  refresh_id = g_timeout_add(500, refresh, NULL);

  gtk_widget_set_visible(box, TRUE);
  return box;
}
