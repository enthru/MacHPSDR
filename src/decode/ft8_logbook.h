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
 * The FT8/FT4 QSO log (ft8_log.adi) read back: what the Configure -> QSO Log
 * page lists, filters by time and resends to a network logger.
 *
 * GLib only, no GTK and no RADIO, so a harness links it as it is.  The file is
 * an operator's: a hand-edited or foreign ADIF is a supported input, so every
 * field is copied bounded and a record that cannot be dated is still listed
 * (time 0) rather than dropped.
 */

#ifndef _FT8_LOGBOOK_H
#define _FT8_LOGBOOK_H

#include <glib.h>
#include <time.h>
#include "wsjtx_wire.h"

typedef struct {
  char      call[16];
  char      grid[12];
  char      mode[12];
  char      rst_sent[8];
  char      rst_rcvd[8];
  char      band[8];
  char      sat_name[16];
  time_t    time_on;     // 0 if the record carries no usable QSO_DATE/TIME_ON
  time_t    time_off;    // falls back to time_on
  long long freq_hz;     // 0 if absent
  char     *record;      // the record as in the file, "<CALL:..>...<EOR>", owned
} FT8_LOG_ENTRY;

// Where the auto-QSO engine appends: ~/.local/share/machpsdr/ft8_log.adi.
// g_free() the result.
extern char *ft8_logbook_path(void);

// Every record in `text` (a whole ADIF document, header optional), in file
// order.  The array owns its entries; g_ptr_array_unref() frees them.
extern GPtrArray *ft8_logbook_parse(const char *text);

// The same, from a file.  A missing file is an empty log, not an error.
extern GPtrArray *ft8_logbook_load(const char *path);

// TRUE if the QSO is inside the last `window_s` seconds before `now` (0 = any
// time).  An undated record shows only with no window.
extern gboolean ft8_logbook_in_window(const FT8_LOG_ENTRY *e, time_t now, long window_s);

// The QSO Logged fields for a resend, the way ft8_qso.c filled them when the
// contact was made.  The pointers in `q` point into `e` and the two strings.
extern void ft8_logbook_qso_info(const FT8_LOG_ENTRY *e, const char *my_call,
                                 const char *my_grid, WSJTX_QSO_INFO *q);

#endif
