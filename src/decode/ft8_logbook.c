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

#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "ft8_logbook.h"

char *ft8_logbook_path(void) {
  return g_build_filename(g_get_home_dir(), ".local", "share", "machpsdr", "ft8_log.adi", NULL);
}

static void entry_free(gpointer p) {
  FT8_LOG_ENTRY *e = p;
  if (e == NULL) return;
  g_free(e->record);
  g_free(e);
}

// The fields of one record, collected while scanning it.
typedef struct {
  FT8_LOG_ENTRY e;
  char date[12], date_off[12], t_on[8], t_off[8], freq[24], submode[12];
} PENDING;

static void copy_val(char *dst, size_t cap, const char *v, size_t n) {
  if (n >= cap) n = cap - 1;
  memcpy(dst, v, n);
  dst[n] = '\0';
}

static void upper(char *s) {
  for (; *s; s++) *s = g_ascii_toupper(*s);
}

static void take_field(PENDING *p, const char *name, const char *v, size_t n) {
  struct { const char *name; char *dst; size_t cap; } map[] = {
    { "CALL",         p->e.call,     sizeof(p->e.call) },
    { "GRIDSQUARE",   p->e.grid,     sizeof(p->e.grid) },
    { "MODE",         p->e.mode,     sizeof(p->e.mode) },
    { "SUBMODE",      p->submode,    sizeof(p->submode) },
    { "RST_SENT",     p->e.rst_sent, sizeof(p->e.rst_sent) },
    { "RST_RCVD",     p->e.rst_rcvd, sizeof(p->e.rst_rcvd) },
    { "BAND",         p->e.band,     sizeof(p->e.band) },
    { "SAT_NAME",     p->e.sat_name, sizeof(p->e.sat_name) },
    { "QSO_DATE",     p->date,       sizeof(p->date) },
    { "QSO_DATE_OFF", p->date_off,   sizeof(p->date_off) },
    { "TIME_ON",      p->t_on,       sizeof(p->t_on) },
    { "TIME_OFF",     p->t_off,      sizeof(p->t_off) },
    { "FREQ",         p->freq,       sizeof(p->freq) },
  };
  for (size_t i = 0; i < G_N_ELEMENTS(map); i++) {
    if (g_ascii_strcasecmp(name, map[i].name) == 0) {
      copy_val(map[i].dst, map[i].cap, v, n);
      return;
    }
  }
}

static gboolean all_digits(const char *s, size_t n) {
  if (strlen(s) != n) return FALSE;
  for (size_t i = 0; i < n; i++) if (!g_ascii_isdigit(s[i])) return FALSE;
  return TRUE;
}

// YYYYMMDD + HHMM[SS], UTC, to a time_t; 0 if either is malformed.
static time_t utc_time(const char *date, const char *hms) {
  if (!all_digits(date, 8)) return 0;
  int sec = 0;
  if (all_digits(hms, 6)) sec = (hms[4] - '0') * 10 + (hms[5] - '0');
  else if (!all_digits(hms, 4)) return 0;
  int y = atoi(date) / 10000, mo = atoi(date) / 100 % 100, d = atoi(date) % 100;
  int h = (hms[0] - '0') * 10 + (hms[1] - '0');
  int mi = (hms[2] - '0') * 10 + (hms[3] - '0');
  // GDateTime refuses an impossible date or time instead of normalising it.
  GDateTime *dt = g_date_time_new_utc(y, mo, d, h, mi, (gdouble)sec);
  if (dt == NULL) return 0;
  time_t t = (time_t)g_date_time_to_unix(dt);
  g_date_time_unref(dt);
  return t;
}

static void finish(PENDING *p, const char *start, const char *end, GPtrArray *out) {
  if (p->e.call[0] == '\0') return;   // no callsign: nothing to list or resend
  FT8_LOG_ENTRY *e = g_new0(FT8_LOG_ENTRY, 1);
  *e = p->e;
  upper(e->call);
  upper(e->band);
  upper(e->mode);
  upper(p->submode);
  // ADIF 3 files FT4 as MFSK/FT4; our own log writes MODE FT4.
  if (strcmp(e->mode, "MFSK") == 0 && p->submode[0]) g_strlcpy(e->mode, p->submode, sizeof(e->mode));
  e->time_on = utc_time(p->date, p->t_on);
  e->time_off = utc_time(p->date_off[0] ? p->date_off : p->date, p->t_off);
  if (e->time_off == 0) e->time_off = e->time_on;
  else if (e->time_on != 0 && e->time_off < e->time_on && !p->date_off[0])
    e->time_off += 24 * 3600;   // over midnight, with only the start date written
  if (p->freq[0]) {
    // ADIF is ASCII whatever the locale; NaN and inf fail the range test.
    double mhz = g_ascii_strtod(p->freq, NULL);
    if (mhz > 0.0 && mhz < 1.0e6) e->freq_hz = llround(mhz * 1.0e6);
  }
  while (start < end && g_ascii_isspace(*start)) start++;
  e->record = g_strndup(start, (gsize)(end - start));
  g_ptr_array_add(out, e);
}

GPtrArray *ft8_logbook_parse(const char *text) {
  GPtrArray *out = g_ptr_array_new_with_free_func(entry_free);
  if (text == NULL) return out;
  const char *s = text, *end = text + strlen(text);
  const char *rec_start = s;
  PENDING p;
  memset(&p, 0, sizeof(p));

  while (s < end) {
    const char *lt = memchr(s, '<', (size_t)(end - s));
    if (lt == NULL) break;
    const char *gt = memchr(lt, '>', (size_t)(end - lt));
    if (gt == NULL) break;
    // <NAME:LEN[:TYPE]> or a bare <EOR>/<EOH>.
    char name[32];
    const char *colon = memchr(lt, ':', (size_t)(gt - lt));
    size_t nlen = (size_t)((colon ? colon : gt) - (lt + 1));
    copy_val(name, sizeof(name), lt + 1, nlen);
    if (colon == NULL) {
      if (g_ascii_strcasecmp(name, "EOR") == 0) {
        finish(&p, rec_start, gt + 1, out);
      }
      if (g_ascii_strcasecmp(name, "EOR") == 0 || g_ascii_strcasecmp(name, "EOH") == 0) {
        // A header's fields are not a QSO; whatever follows starts afresh.
        memset(&p, 0, sizeof(p));
        rec_start = gt + 1;
      }
      s = gt + 1;
      continue;
    }
    // The length is a count off the file: clamp it to what the file holds.
    char *lend = NULL;
    long len = strtol(colon + 1, &lend, 10);
    if (lend == colon + 1 || len < 0) { s = gt + 1; continue; }
    const char *v = gt + 1;
    if (len > end - v) len = (long)(end - v);
    take_field(&p, name, v, (size_t)len);
    s = v + len;
  }
  return out;
}

GPtrArray *ft8_logbook_load(const char *path) {
  char *text = NULL;
  if (path == NULL || !g_file_get_contents(path, &text, NULL, NULL))
    return g_ptr_array_new_with_free_func(entry_free);
  GPtrArray *a = ft8_logbook_parse(text);
  g_free(text);
  return a;
}

gboolean ft8_logbook_in_window(const FT8_LOG_ENTRY *e, time_t now, long window_s) {
  if (e == NULL) return FALSE;
  if (window_s <= 0) return TRUE;
  if (e->time_on == 0) return FALSE;
  return e->time_on > now - window_s && e->time_on <= now + 60;
}

void ft8_logbook_qso_info(const FT8_LOG_ENTRY *e, const char *my_call,
                          const char *my_grid, WSJTX_QSO_INFO *q) {
  memset(q, 0, sizeof(*q));
  q->time_on = e->time_on;
  q->time_off = e->time_off;
  q->dx_call = e->call;
  q->dx_grid = e->grid;
  q->tx_hz = e->freq_hz;
  q->mode = e->mode[0] ? e->mode : "FT8";
  q->rst_sent = e->rst_sent;
  q->rst_rcvd = e->rst_rcvd;
  q->my_call = my_call ? my_call : "";
  q->my_grid = my_grid ? my_grid : "";
}
