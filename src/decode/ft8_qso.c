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
#include "log.h"
#include <stdio.h>
#include <stdarg.h>
#include <string.h>
#include <strings.h>
#include "time_compat.h"   // <time.h> + gmtime_r() on Windows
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
#include "ft8_encoder.h"
#include "ft8_qso.h"
#include "qo100.h"
#include "ft8_udp.h"
#include "ft8_dxcc.h"

// QSO sequence states.  "ANS" = we answered a CQ; "CQ" = we called CQ.
typedef enum {
  ST_IDLE,
  ST_CALLING_CQ,       // sending "CQ MYCALL GRID", waiting for an answer
  ST_CQ_SENT_REPORT,   // answered -> sent "DX MYCALL -rpt", waiting for R-rpt
  ST_CQ_SENT_RR73,     // sent "DX MYCALL RR73", waiting for 73 (or done)
  ST_ANS_SENT_GRID,    // sent "DX MYCALL GRID", waiting for a report
  ST_ANS_SENT_RREPORT, // sent "DX MYCALL R-rpt", waiting for RR73
  ST_ANS_SENT_73,      // sent "DX MYCALL 73" (final, one shot)
  ST_FREE              // repeating a manual free-text message
} qso_state_t;

#define WATCHDOG_CYCLES 5     // give up after this many of our TX with no progress

static qso_state_t state = ST_IDLE;
static char   my_call[16] = "";
static char   my_grid[8]  = "";
static char   dx_call[16] = "";
static char   dx_grid[8]  = "";
static int    sent_report = 0;   // report we send the DX (from received SNR)
static int    recv_report = 0;   // report the DX sends us
// Whether each report is KNOWN: 0 dB is an ordinary report, so the value
// itself cannot double as "not yet" (a measured +00 used to be shown and sent
// as the -15 placeholder, and a QSO with no report exchanged was logged +00).
static gboolean sent_ok = FALSE;
static gboolean recv_ok = FALSE;
static time_t qso_t0 = 0;        // when this partner was taken on (ADIF TIME_ON)
static gboolean tx_even = TRUE;
static gboolean tx_enabled = FALSE; // master TX gate (WSJT-X "Enable Tx")
static gboolean auto_seq = TRUE;    // auto-advance the sequence on RX ("Auto Seq")

static char   pending_msg[32]  = "";  // message to (re)transmit each of our slots
static char   prepared_msg[32] = "";  // last message actually synthesized
static gboolean have_pending = FALSE;
static gboolean need_arm = FALSE;      // (re)arm the scheduler on the next poll

static char   last_utc[8] = "";       // decoder slot label last processed
static int    last_n = 0;             // how many of that slot's decodes were handled
static gboolean prev_active = FALSE;   // ft8_tx_active() on the previous poll
static int    cycles = 0;             // our TX completions since last progress
static gboolean logged = FALSE;        // this QSO already written to the log
static char   status[96] = "Idle";
static guint  poll_id = 0;

#define TX_WATCHDOG_SEC (6*60)         // auto-disable Tx after this long w/o progress
static time_t tx_enabled_since = 0;    // when Tx was last enabled or progressed
static gboolean prev_txen = FALSE;      // tx_enabled on the previous poll

// Map a frequency (Hz) to an amateur band code (0 = unknown): metres for HF-VHF,
// MINUS centimetres above that (-70 = 70cm, -13 = 13cm, -3 = 3cm), so the code
// round-trips through ADIF's BAND spelling ("20m", "13cm") without the two
// scales colliding.  Used to stamp BAND and to key per-band worked tracking.
static int band_from_hz(long long hz) {
  double m = (double)hz / 1.0e6;
  if (m >= 1.8   && m < 2.0)    return 160;
  if (m >= 3.5   && m < 4.0)    return 80;
  if (m >= 5.25  && m < 5.5)    return 60;
  if (m >= 7.0   && m < 7.3)    return 40;
  if (m >= 10.1  && m < 10.15)  return 30;
  if (m >= 14.0  && m < 14.35)  return 20;
  if (m >= 18.06 && m < 18.17)  return 17;
  if (m >= 21.0  && m < 21.45)  return 15;
  if (m >= 24.89 && m < 24.99)  return 12;
  if (m >= 28.0  && m < 29.7)   return 10;
  if (m >= 50.0  && m < 54.0)   return 6;
  if (m >= 70.0  && m < 71.0)   return 4;
  if (m >= 144.0 && m < 148.0)  return 2;
  if (m >= 420.0 && m < 450.0)  return -70;
  if (m >= 1240.0 && m < 1300.0) return -23;
  if (m >= 2300.0 && m < 2450.0) return -13;
  if (m >= 10000.0 && m < 10500.0) return -3;
  return 0;
}

// ADIF spelling of a band code; "" for 0.
static void band_name(int band, char *out, int outsz) {
  if (band > 0)      snprintf(out, (size_t)outsz, "%dm", band);
  else if (band < 0) snprintf(out, (size_t)outsz, "%dcm", -band);
  else if (outsz > 0) out[0] = '\0';
}

// The inverse, for a BAND field read back from the log ("20M", "13cm").
static int band_parse(const char *s) {
  int n = atoi(s);
  if (n <= 0) return 0;
  while (*s >= '0' && *s <= '9') s++;
  return g_ascii_strncasecmp(s, "cm", 2) == 0 ? -n : n;
}

// A QO-100 contact is logged at its UPLINK (that is the band LoTW and every
// logger file a satellite QSO under: 13cm), with the downlink the receiver
// listened to as the RX side.  The transponder is a constant translation, so
// the uplink is the downlink minus QO100_TP_OFFSET.  The bounds are repeated
// from qo100.c so this file (and the harness that #includes it) needs nothing
// linked.  Returns 0 off the satellite.
static long long qo100_uplink_of(long long downlink_hz) {
  if ((downlink_hz >= QO100_NB_DOWN_LOW && downlink_hz <= QO100_NB_DOWN_HIGH) ||
      (downlink_hz >= QO100_WB_DOWN_LOW && downlink_hz <= QO100_WB_DOWN_HIGH))
    return downlink_hz - QO100_TP_OFFSET;
  return 0;
}

// The frequency a contact is logged at, from the frequency listened to.
long long ft8_qso_log_hz(long long rx_hz) {
  long long up = qo100_uplink_of(rx_hz);
  return up > 0 ? up : rx_hz;
}

// Fetch one "<FIELD:len>value" from an ADIF line into out; FALSE if absent.
static gboolean adif_get(const char *line, const char *field, char *out, int outsz) {
  char tag[32];
  int tn = snprintf(tag, sizeof(tag), "<%s:", field);
  const char *p = strstr(line, tag);
  if (!p) return FALSE;
  p += tn;
  int len = atoi(p);
  const char *gt = strchr(p, '>');
  if (!gt || len <= 0) return FALSE;
  const char *val = gt + 1;
  int n = len < outsz - 1 ? len : outsz - 1;
  // The length in the tag is a number in a FILE, so it is a claim and not a
  // bound: clamping it to the output buffer alone still copies `n` bytes from
  // wherever `val` points.  A truncated record ("<CALL:15>AB" at the end of the
  // line, which is what a log cut short by a full disk or a crash looks like)
  // then reads past the end of the caller's line buffer.
  int avail = (int)strlen(val);
  if (n > avail) n = avail;
  memcpy(out, val, (size_t)n);
  out[n] = '\0';
  return TRUE;
}

// Set of callsigns already logged (worked-before), loaded from the ADIF log and
// kept updated as QSOs complete.  Keys are uppercased g_strdup'd callsigns.
static GHashTable *worked = NULL;
// Set of DXCC entity indices worked on ANY band ("new DXCC ever"): key = ent.
static GHashTable *worked_dxcc = NULL;
// Set of (band,entity) pairs worked ("new DXCC on this band"): key = band*1000+ent.
static GHashTable *worked_dxcc_band = NULL;

static void worked_add(const char *call, int band) {
  if (!worked || !call || !call[0]) return;
  char up[16]; int j = 0;
  for (int i = 0; call[i] && j < 15; i++) up[j++] = g_ascii_toupper(call[i]);
  up[j] = '\0';
  if (!g_hash_table_contains(worked, up)) g_hash_table_add(worked, g_strdup(up));
  // Remember the DXCC entity (mixed-band and per-band) so a later decode from the
  // same country is not flagged as new.
  int ent = ft8_dxcc_entity(up);
  if (ent >= 0) {
    if (worked_dxcc) g_hash_table_add(worked_dxcc, GINT_TO_POINTER(ent));
    if (band != 0 && worked_dxcc_band)
      g_hash_table_add(worked_dxcc_band, GINT_TO_POINTER(band * 1000 + ent));
  }
}

// Parse one ADIF record line (our log writes one <...><EOR> per line): pull the
// callsign and its band (from BAND, or derived from FREQ for older records).
static void worked_parse_line(const char *line) {
  char call[16];
  if (!adif_get(line, "CALL", call, sizeof(call))) return;
  int band = 0;
  char buf[16];
  if (adif_get(line, "BAND", buf, sizeof(buf))) band = band_parse(buf);  // "20M" -> 20
  else if (adif_get(line, "FREQ", buf, sizeof(buf)))
    band = band_from_hz((long long)(g_ascii_strtod(buf, NULL) * 1.0e6));   // ADIF is ASCII
  worked_add(call, band);
}

static void worked_load(void) {
  worked = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
  worked_dxcc = g_hash_table_new(g_direct_hash, g_direct_equal);
  worked_dxcc_band = g_hash_table_new(g_direct_hash, g_direct_equal);
  char path[512];
  snprintf(path, sizeof(path), "%s/.local/share/machpsdr/ft8_log.adi", g_get_home_dir());
  FILE *f = fopen(path, "r");
  if (f == NULL) return;
  char line[1024];
  while (fgets(line, sizeof(line), f) != NULL) worked_parse_line(line);
  fclose(f);
}

gboolean ft8_qso_worked(const char *call) {
  if (!worked || !call || !call[0]) return FALSE;
  char up[16]; int j = 0;
  for (int i = 0; call[i] && j < 15; i++) up[j++] = g_ascii_toupper(call[i]);
  up[j] = '\0';
  return g_hash_table_contains(worked, up);
}

// TRUE if `call` resolves to a DXCC entity we have not logged before on ANY band
// — i.e. a brand "new one".  Unknown/unresolvable calls return FALSE so we never
// false-alarm.
gboolean ft8_qso_new_dxcc(const char *call) {
  if (!worked_dxcc || !call || !call[0]) return FALSE;
  int ent = ft8_dxcc_entity(call);
  if (ent < 0) return FALSE;
  return !g_hash_table_contains(worked_dxcc, GINT_TO_POINTER(ent));
}

// TRUE if `call`'s DXCC entity has not been worked on the band that `dial_hz`
// falls in — a "new one on this band".  FALSE for unknown calls or an
// out-of-band dial.
gboolean ft8_qso_new_dxcc_band(const char *call, long long dial_hz) {
  if (!worked_dxcc_band || !call || !call[0]) return FALSE;
  int band = band_from_hz(ft8_qso_log_hz(dial_hz));
  if (band == 0) return FALSE;
  int ent = ft8_dxcc_entity(call);
  if (ent < 0) return FALSE;
  return !g_hash_table_contains(worked_dxcc_band, GINT_TO_POINTER(band * 1000 + ent));
}

// Country name for a decoded call (via cty.dat), or NULL if unresolved.
const char *ft8_qso_country(const char *call) {
  int ent = ft8_dxcc_entity(call);
  return ent >= 0 ? ft8_dxcc_name(ent) : NULL;
}

// ---- small text helpers ----------------------------------------------------
static gboolean is_grid(const char *s) {
  int n = (int)strlen(s);
  if (n != 4 && n != 6) return FALSE;
  // "RR73" fits the grid pattern (RR = field, 73 = square) and is reserved by
  // the protocol for the sign-off; read as a grid it was logged as GRIDSQUARE.
  if (strcmp(s, "RR73") == 0) return FALSE;
  if (s[0] < 'A' || s[0] > 'R' || s[1] < 'A' || s[1] > 'R') return FALSE;
  if (s[2] < '0' || s[2] > '9' || s[3] < '0' || s[3] > '9') return FALSE;
  return TRUE;
}
static gboolean is_report(const char *s) {           // "-12" / "+05"
  return (s[0] == '-' || s[0] == '+') && g_ascii_isdigit(s[1]);
}
static gboolean has_roger(const char *s) {           // "R-12" / "R+05"
  return s[0] == 'R' && (s[1] == '-' || s[1] == '+');
}
static gboolean is_rr73(const char *s) {
  return strcmp(s, "RR73") == 0 || strcmp(s, "RRR") == 0;
}
static gboolean is_73(const char *s) {
  return strcmp(s, "73") == 0;
}
static int parse_report(const char *s) {             // "-12"/"R-09" -> int
  if (s[0] == 'R') s++;
  return atoi(s);
}
static int clamp_report(float snr) {
  int r = (int)lroundf(snr);
  if (r < -24) r = -24;
  if (r > 20) r = 20;
  return r;
}
static gboolean same_dx(const char *call) {
  return dx_call[0] && strcasecmp(call, dx_call) == 0;
}

// Slot parity from a decoder "hhmmss" label.  For FT8 the 15 s slot index is
// seconds-of-day/15.  For FT4 the slot is 7.5 s: the decoder rounds each 7.5 s
// boundary to the nearest whole second when it stamps the label (see
// ft8_decoder.c add_audio), so slot index = seconds-of-day*2/15 recovers the
// right parity (odd-index boundaries land on x.5 → rounded up).
static gboolean slot_even_from_utc(const char *utc) {
  int hh = (utc[0]-'0')*10 + (utc[1]-'0');
  int mm = (utc[2]-'0')*10 + (utc[3]-'0');
  int ss = (utc[4]-'0')*10 + (utc[5]-'0');
  long sod = hh*3600L + mm*60L + ss;
  long slot = (radio && radio->ft8_proto) ? (sod * 2) / 15 : sod / 15;
  return (slot % 2) == 0;
}

// ---- outgoing message construction -----------------------------------------
static void set_pending(const char *fmt, ...) {
  va_list ap;
  va_start(ap, fmt);
  vsnprintf(pending_msg, sizeof(pending_msg), fmt, ap);
  va_end(ap);
  have_pending = TRUE;
  need_arm = TRUE;   // a new outgoing message -> queue it for our next slot
}

static void msg_cq(void) {
  // Optional directed-CQ modifier ("DX"/"EU"/… or nnn) → "CQ <dir> CALL GRID".
  const char *dir = (radio && radio->ft8_cq_dir[0]) ? radio->ft8_cq_dir : NULL;
  if (dir && my_grid[0]) set_pending("CQ %s %s %s", dir, my_call, my_grid);
  else if (dir)          set_pending("CQ %s %s", dir, my_call);
  else if (my_grid[0])   set_pending("CQ %s %s", my_call, my_grid);
  else                   set_pending("CQ %s", my_call);
}
static void msg_grid(void)    { set_pending("%s %s %s", dx_call, my_call, my_grid); }
static void msg_report(void)  { set_pending("%s %s %+03d", dx_call, my_call, sent_report); }
static void msg_rreport(void) { set_pending("%s %s R%+03d", dx_call, my_call, sent_report); }
static void msg_rr73(void)    { set_pending("%s %s RR73", dx_call, my_call); }
static void msg_73(void)      { set_pending("%s %s 73", dx_call, my_call); }

static void progress(void) { cycles = 0; tx_enabled_since = time(NULL); }

static void set_sent_report(float snr) { sent_report = clamp_report(snr); sent_ok = TRUE; }
static void set_recv_report(const char *extra) { recv_report = parse_report(extra); recv_ok = TRUE; }

// ---- ADIF logging ----------------------------------------------------------
static void adif_field(char **p, const char *name, const char *val) {
  *p += sprintf(*p, "<%s:%d>%s ", name, (int)strlen(val), val);
}

static void log_qso(void) {
  if (logged) return;
  logged = TRUE;

  time_t now = time(NULL);
  time_t t0 = (qso_t0 > 0 && qso_t0 <= now) ? qso_t0 : now;
  struct tm tmv, tmo;
  gmtime_r(&t0, &tmv);
  gmtime_r(&now, &tmo);
  char date[9], tm_on[7], tm_off[7], rs[8] = "", rr[8] = "";
  snprintf(date, sizeof(date), "%04d%02d%02d", tmv.tm_year+1900, tmv.tm_mon+1, tmv.tm_mday);
  snprintf(tm_on, sizeof(tm_on), "%02d%02d%02d", tmv.tm_hour, tmv.tm_min, tmv.tm_sec);
  snprintf(tm_off, sizeof(tm_off), "%02d%02d%02d", tmo.tm_hour, tmo.tm_min, tmo.tm_sec);
  if (sent_ok) snprintf(rs, sizeof(rs), "%+03d", sent_report);
  if (recv_ok) snprintf(rr, sizeof(rr), "%+03d", recv_report);
  long long dial = 0;
  if (radio && radio->active_receiver) {
    // Where the receiver LISTENS: under ctun/freetune the dial is the span
    // centre, up to half a span away from the signal (or on another band).
    dial = receiver_tuned_frequency(radio->active_receiver);
  }
  long long rx_hz = dial > 0 ? dial + (radio ? radio->ft8_tx_offset : 0) : 0;
  long long tx_hz = ft8_qso_log_hz(rx_hz);
  gboolean sat = tx_hz != rx_hz;
  // ADIF is an ASCII interchange format read by other loggers: under a
  // comma-decimal locale "%.6f" wrote <FREQ:9>14,074000, which is a malformed
  // field everywhere it is sent (the log file, and the WSJT-X UDP message).
  char freq[24], freq_rx[24];
  g_ascii_formatd(freq, sizeof(freq), "%.6f", (double)tx_hz / 1.0e6);
  g_ascii_formatd(freq_rx, sizeof(freq_rx), "%.6f", (double)rx_hz / 1.0e6);
  int band = band_from_hz(tx_hz);
  char bandstr[8], bandstr_rx[8];
  band_name(band, bandstr, sizeof(bandstr));
  band_name(band_from_hz(rx_hz), bandstr_rx, sizeof(bandstr_rx));

  char rec[640], *p = rec;
  adif_field(&p, "CALL", dx_call);
  if (dx_grid[0]) adif_field(&p, "GRIDSQUARE", dx_grid);
  adif_field(&p, "MODE", (radio && radio->ft8_proto) ? "FT4" : "FT8");
  if (rs[0]) adif_field(&p, "RST_SENT", rs);
  if (rr[0]) adif_field(&p, "RST_RCVD", rr);
  adif_field(&p, "QSO_DATE", date);
  adif_field(&p, "TIME_ON", tm_on);
  adif_field(&p, "TIME_OFF", tm_off);
  if (bandstr[0]) adif_field(&p, "BAND", bandstr);
  if (tx_hz > 0) adif_field(&p, "FREQ", freq);
  if (sat) {
    if (bandstr_rx[0]) adif_field(&p, "BAND_RX", bandstr_rx);
    adif_field(&p, "FREQ_RX", freq_rx);
    adif_field(&p, "PROP_MODE", "SAT");
    adif_field(&p, "SAT_NAME", "QO-100");
  }
  p += sprintf(p, "<EOR>\n");

  char path[512];
  snprintf(path, sizeof(path), "%s/.local/share/machpsdr/ft8_log.adi", g_get_home_dir());
  FILE *f = fopen(path, "a");
  if (f) { fputs(rec, f); fclose(f); }
  // Also push to a network logger (WSJT-X protocol), if enabled.
  WSJTX_QSO_INFO q = {
    .time_on = t0, .time_off = now,
    .dx_call = dx_call, .dx_grid = dx_grid,
    .tx_hz = tx_hz,
    .mode = (radio && radio->ft8_proto) ? "FT4" : "FT8",
    .rst_sent = rs, .rst_rcvd = rr,
    .my_call = my_call, .my_grid = my_grid,
  };
  ft8_udp_log(&q, rec);
  worked_add(dx_call, band);
  log_info("ft8-qso: logged %s on %s\n", dx_call, bandstr[0] ? bandstr : "?");
}

// ---- state control ---------------------------------------------------------
static void go_idle(const char *why) {
  state = ST_IDLE;
  have_pending = FALSE;
  need_arm = FALSE;
  tx_enabled = FALSE;
  pending_msg[0] = prepared_msg[0] = '\0';
  cycles = 0;
  ft8_tx_disarm();
  snprintf(status, sizeof(status), "%s", why ? why : "Idle");
}

// Take on a new partner.  Everything that belongs to ONE QSO starts here, so a
// repeat of Tx4/Tx5 to the partner just logged cannot log them a second time.
static void set_dx(const char *call, const char *grid) {
  snprintf(dx_call, sizeof(dx_call), "%s", call);
  snprintf(dx_grid, sizeof(dx_grid), "%s", is_grid(grid) ? grid : "");
  sent_report = recv_report = 0;
  sent_ok = recv_ok = FALSE;
  logged = FALSE;
  qso_t0 = time(NULL);
}

// Process one decoded message against the current QSO state.
static void handle_decode(const FT8_DECODE *d) {
  if (d->call_de[0] == '\0' || my_call[0] == '\0') return;
  gboolean to_me = strcasecmp(d->call_to, my_call) == 0;
  if (!to_me) return;

  // Manual operation: the operator drives Tx selection, but what the partner
  // sends is still what the log needs (a QSO finished by hand used to be
  // logged never, or without the report received).
  if (!auto_seq) {
    if (!same_dx(d->call_de)) return;
    if (!dx_grid[0] && is_grid(d->extra))
      snprintf(dx_grid, sizeof(dx_grid), "%s", d->extra);
    if (has_roger(d->extra) || is_report(d->extra)) set_recv_report(d->extra);
    return;
  }

  switch (state) {
    case ST_CALLING_CQ:
      // Someone answered: "MYCALL DXCALL GRID" (or straight with a report).
      // A sign-off or roger is the tail of a QSO already over — typically the
      // last partner's 73 — and answering it with a report starts a QSO with a
      // station that has stopped listening.
      if (is_73(d->extra) || is_rr73(d->extra) || has_roger(d->extra)) break;
      set_dx(d->call_de, d->extra);
      set_sent_report(d->snr);
      if (is_report(d->extra)) {
        // Called straight with a report (the caller skipped Tx1): the answer
        // is the roger-report, as if we had been the one to call.
        set_recv_report(d->extra);
        msg_rreport();
        state = ST_ANS_SENT_RREPORT;
        snprintf(status, sizeof(status), "Working %s: R%+03d (rcvd %+03d)",
                 dx_call, sent_report, recv_report);
      } else {
        msg_report();
        state = ST_CQ_SENT_REPORT;
        snprintf(status, sizeof(status), "Working %s: sent %+03d", dx_call, sent_report);
      }
      progress();
      break;

    case ST_CQ_SENT_REPORT:
      if (!same_dx(d->call_de)) break;
      if (has_roger(d->extra) || is_report(d->extra)) {
        set_recv_report(d->extra);
        msg_rr73();
        log_qso();
        state = ST_CQ_SENT_RR73;
        snprintf(status, sizeof(status), "Working %s: RR73 (rcvd %+03d)", dx_call, recv_report);
        progress();
      } else if (is_rr73(d->extra) || is_73(d->extra)) {
        // The partner signed off already (they took our report as the
        // exchange): a final 73, not an RR73 asking for one more over.
        msg_73();
        log_qso();
        state = ST_ANS_SENT_73;
        snprintf(status, sizeof(status), "Working %s: 73", dx_call);
        progress();
      }
      break;

    case ST_CQ_SENT_RR73:
      if (same_dx(d->call_de) && (is_73(d->extra) || is_rr73(d->extra)))
        go_idle("QSO complete");
      break;

    case ST_ANS_SENT_GRID:
      if (!same_dx(d->call_de)) break;
      if (is_rr73(d->extra) || is_73(d->extra)) {          // fast finish
        msg_73();
        log_qso();
        state = ST_ANS_SENT_73;
        snprintf(status, sizeof(status), "Working %s: 73", dx_call);
        progress();
      } else if (is_report(d->extra) && !has_roger(d->extra)) {
        set_recv_report(d->extra);
        set_sent_report(d->snr);
        msg_rreport();
        state = ST_ANS_SENT_RREPORT;
        snprintf(status, sizeof(status), "Working %s: R%+03d (rcvd %+03d)",
                 dx_call, sent_report, recv_report);
        progress();
      }
      break;

    case ST_ANS_SENT_RREPORT:
      if (!same_dx(d->call_de)) break;
      if (is_rr73(d->extra) || is_73(d->extra) || has_roger(d->extra)) {
        if (has_roger(d->extra)) set_recv_report(d->extra);
        msg_73();
        log_qso();
        state = ST_ANS_SENT_73;
        snprintf(status, sizeof(status), "Working %s: 73", dx_call);
        progress();
      }
      break;

    default:
      break;
  }
}

// FT8 goes out only through the DIGU branch of add_mic_sample().
static gboolean tx_mode_ok(void) {
  return radio && radio->can_transmit && radio->transmitter &&
         transmitter_get_mode(radio->transmitter) == DIGU;
}

// Mark every decode already listed as handled, so a sequence started now acts
// only on what is decoded from here on (not on the last partner's 73).
static void skip_listed_decodes(void) {
  FT8_DECODE d[64];
  last_n = ft8_decoder_get_decodes(d, 64, last_utc);
}

// ---- poll timer (GTK main thread) ------------------------------------------
static gboolean qso_poll(gpointer data) {
  if (state == ST_IDLE) { prev_active = FALSE; prev_txen = FALSE; return G_SOURCE_CONTINUE; }

  // 0) Tx watchdog: auto-disable Tx after a long stretch with no progress so a
  // forgotten CQ or unanswered call can't key the rig indefinitely.
  if (tx_enabled && !prev_txen) tx_enabled_since = time(NULL);
  prev_txen = tx_enabled;
  if (tx_enabled && (time(NULL) - tx_enabled_since) > TX_WATCHDOG_SEC) {
    ft8_qso_set_tx_enabled(FALSE);
    snprintf(status, sizeof(status), "Tx watchdog — disabled");
  }

  // 1) Process a freshly completed slot's decodes exactly once.
  FT8_DECODE d[64];
  char utc[8] = "";
  int n = ft8_decoder_get_decodes(d, 64, utc);
  // The decoder's list grows within a slot (overlapping decode windows), so a
  // decode is new when it sits past the count last handled — not merely when the
  // slot label changes.  Each is acted on exactly once either way.
  int first = (strcmp(utc, last_utc) == 0) ? last_n : 0;
  if (n > first && utc[0]) {
    snprintf(last_utc, sizeof(last_utc), "%s", utc);
    last_n = n;
    for (int i = first; i < n && state != ST_IDLE; i++) handle_decode(&d[i]);
  }

  // 2) React to the end of one of our transmissions.
  gboolean act = ft8_tx_active();
  if (prev_active && !act) {
    // Did the over that just ended carry the CURRENT message?  Not when the
    // reply was decided past the replace window: the previous message went
    // out instead, and the reply is still to be sent.  The final 73 used to
    // be dropped exactly then — the state already said "73", so the end of
    // the stale R-report over was taken as the end of the 73.
    gboolean sent_pending = have_pending && strcmp(prepared_msg, pending_msg) == 0;
    if (sent_pending) cycles++;
    // A sign-off on the air ends the QSO for the log, however it was chosen
    // (Auto Seq logs on the decision already; by hand this is the only place).
    if (sent_pending && dx_call[0] &&
        (state == ST_CQ_SENT_RR73 || state == ST_ANS_SENT_73))
      log_qso();
    if (state == ST_ANS_SENT_73 && sent_pending) {
      go_idle("QSO complete");                 // final 73 sent once
    } else if (auto_seq && state != ST_CALLING_CQ && state != ST_FREE &&
               cycles >= WATCHDOG_CYCLES) {
      go_idle("No reply — stopped");
    } else if (have_pending) {
      need_arm = TRUE;                         // repeat the current message next cycle
    }
  }
  prev_active = act;

  // 3) The reply was decided after our slot began and the previous message is
  // already going out: swap it in while the over is young enough to restart
  // (ft8_tx_replace refuses otherwise, and it waits for the next slot below).
  if (need_arm && have_pending && tx_enabled && act && state != ST_IDLE &&
      strcmp(pending_msg, prepared_msg) != 0 &&
      ft8_tx_replace(pending_msg, (float)radio->ft8_tx_offset, tx_even)) {
    log_info("ft8-qso: late reply, replacing the over with '%s'\n", pending_msg);
    snprintf(prepared_msg, sizeof(prepared_msg), "%s", pending_msg);
    need_arm = FALSE;
  }

  // 4) (Re)arm the pending message once per cycle for our next matching slot.
  // Gated by Enable Tx, and by a transmitter that can send it: the waveform is
  // substituted for the mic only in DIGU (transmitter.c), so in any other mode
  // MOX would put the microphone on the air until the watchdog dropped it.
  if (need_arm && have_pending && tx_enabled && !act && state != ST_IDLE &&
      !tx_mode_ok()) {
    ft8_qso_set_tx_enabled(FALSE);
    snprintf(status, sizeof(status), "Tx needs DIGU on a radio that transmits");
    log_error("ft8-qso: not arming — transmitter mode is not DIGU or the radio cannot transmit\n");
  }
  if (need_arm && have_pending && tx_enabled && !act && state != ST_IDLE) {
    if (strcmp(pending_msg, prepared_msg) != 0) {
      if (ft8_tx_prepare(pending_msg, (float)radio->ft8_tx_offset))
        snprintf(prepared_msg, sizeof(prepared_msg), "%s", pending_msg);
    }
    // Arm only when a valid waveform for the current message is ready; a
    // non-standard call may be unencodable for this step (grid/report), in
    // which case we surface it rather than transmitting a stale waveform.
    if (strcmp(pending_msg, prepared_msg) == 0) {
      log_debug_area(LOG_TX, "ft8-qso: arming Tx '%s' (offset=%d even=%d)\n",
              pending_msg, radio->ft8_tx_offset, tx_even);
      ft8_tx_arm(tx_even);
      need_arm = FALSE;
    } else {
      log_error("ft8-qso: cannot encode '%s' — not arming\n", pending_msg);
      snprintf(status, sizeof(status), "Can't encode: %s", pending_msg);
    }
  }
  return G_SOURCE_CONTINUE;
}

// ===========================================================================
// Public API
// ===========================================================================
void ft8_qso_init(void) {
  worked_load();
  // 200 ms: a reply decided just after our slot began has the late-start
  // window (2 s FT8, 1 s FT4) to reach the encoder; a 500 ms poll spent a
  // quarter of FT4's of it waiting.
  if (poll_id == 0) poll_id = g_timeout_add(200, qso_poll, NULL);
}

void ft8_qso_start_cq(void) {
  if (!radio || radio->station_call[0] == '\0') {
    snprintf(status, sizeof(status), "Set your callsign in Configure -> FT8");
    return;
  }
  snprintf(my_call, sizeof(my_call), "%s", radio->station_call);
  snprintf(my_grid, sizeof(my_grid), "%s", radio->station_grid);
  dx_call[0] = dx_grid[0] = '\0';
  tx_even = radio->ft8_tx_even;
  prepared_msg[0] = '\0';
  skip_listed_decodes();
  progress();                    // an operator action restarts the Tx watchdog
  state = ST_CALLING_CQ;
  tx_enabled = TRUE;
  msg_cq();
  snprintf(status, sizeof(status), "Calling CQ");
}

void ft8_qso_answer(const FT8_DECODE *d) {
  if (!radio || radio->station_call[0] == '\0') {
    log_error("ft8-qso: no callsign set (Configure -> FT8) — cannot Tx\n");
    snprintf(status, sizeof(status), "Set your callsign in Configure -> FT8");
    return;
  }
  if (d == NULL || d->call_de[0] == '\0') return;
  snprintf(my_call, sizeof(my_call), "%s", radio->station_call);
  snprintf(my_grid, sizeof(my_grid), "%s", radio->station_grid);
  if (my_grid[0] == '\0') {
    log_error("ft8-qso: no grid set (Configure -> FT8) — cannot answer\n");
    snprintf(status, sizeof(status), "Set your grid in Configure -> FT8");
    return;
  }
  if (strlen(d->utc) != 6) return;   // no slot, no parity to answer in
  set_dx(d->call_de, d->extra);
  // Transmit in the slot opposite the one we heard the DX in.
  tx_even = !slot_even_from_utc(d->utc);
  prepared_msg[0] = '\0';
  last_utc[0] = '\0';
  last_n = 0;
  progress();
  state = ST_ANS_SENT_GRID;
  tx_enabled = TRUE;
  msg_grid();
  snprintf(status, sizeof(status), "Answering %s", dx_call);
}

void ft8_qso_halt(void) {
  go_idle("Idle");
}

// Halt keeps the partner (Tx1..Tx5 stay filled, so the QSO can be resumed by
// picking a message); Clear forgets it too, as WSJT-X's "Clear DX" does.
void ft8_qso_clear(void) {
  go_idle("Idle");
  set_dx("", "");
}

gboolean ft8_qso_active(void) {
  return state != ST_IDLE;
}

const char *ft8_qso_status(void) {
  return status;
}

const char *ft8_qso_next_tx(void) {
  return have_pending ? pending_msg : "";
}

const char *ft8_qso_dx_call(void) {
  return dx_call;
}

void ft8_qso_set_tx_enabled(gboolean en) {
  // With nothing under way Enable Tx calls CQ, as WSJT-X does with Tx6 next.
  // It used to set the flag and nothing else: the button went red, the status
  // stayed "Idle" and nothing was ever sent — the panel has no other CQ button
  // than picking Tx6 first.
  if (en && state == ST_IDLE) {
    ft8_qso_start_cq();          // sets tx_enabled itself, or says why it cannot
    return;
  }
  tx_enabled = en;
  if (!en) {
    ft8_tx_disarm();
    if (state != ST_IDLE) snprintf(status, sizeof(status), "Tx disabled");
  } else if (have_pending) {
    need_arm = TRUE;
  }
}
gboolean ft8_qso_tx_enabled(void) { return tx_enabled; }

void ft8_qso_set_auto(gboolean en) { auto_seq = en; }
gboolean ft8_qso_auto(void) { return auto_seq; }

// Build the six standard messages (Tx1..Tx6) into out[0..5] from the current
// call/grid/DX/report context.  Returns the 1-based index of the message that
// equals the currently queued one, or 0 if none.
int ft8_qso_messages(char out[6][32]) {
  const char *mc = (radio && radio->station_call[0]) ? radio->station_call : my_call;
  const char *mg = (radio && radio->station_grid[0]) ? radio->station_grid : my_grid;
  int sr = sent_ok ? sent_report : -15;      // placeholder until measured
  if (dx_call[0]) {
    snprintf(out[0], 32, "%s %s %s",  dx_call, mc, mg);
    snprintf(out[1], 32, "%s %s %+03d",  dx_call, mc, sr);
    snprintf(out[2], 32, "%s %s R%+03d", dx_call, mc, sr);
    snprintf(out[3], 32, "%s %s RR73", dx_call, mc);
    snprintf(out[4], 32, "%s %s 73",   dx_call, mc);
  } else {
    for (int i = 0; i < 5; i++) out[i][0] = '\0';
  }
  const char *dir = (radio && radio->ft8_cq_dir[0]) ? radio->ft8_cq_dir : NULL;
  if (dir && mg[0]) snprintf(out[5], 32, "CQ %s %s %s", dir, mc, mg);
  else if (dir)     snprintf(out[5], 32, "CQ %s %s", dir, mc);
  else if (mg[0])   snprintf(out[5], 32, "CQ %s %s", mc, mg);
  else              snprintf(out[5], 32, "CQ %s", mc);

  for (int i = 0; i < 6; i++)
    if (have_pending && strcmp(out[i], pending_msg) == 0) return i + 1;
  return 0;
}

// Manually queue Tx message idx (1..6), setting the matching sequence state so
// Auto Seq (if on) continues from there.  Tx6 (CQ) needs a callsign; Tx1..Tx5
// need a selected DX station.
void ft8_qso_select_tx(int idx) {
  if (!radio || radio->station_call[0] == '\0') {
    snprintf(status, sizeof(status), "Set your callsign in Configure -> FT8");
    return;
  }
  snprintf(my_call, sizeof(my_call), "%s", radio->station_call);
  snprintf(my_grid, sizeof(my_grid), "%s", radio->station_grid);

  // From idle the decode list has not been followed: what is listed is the
  // past, not a reply to what we are about to send.
  if (state == ST_IDLE && idx >= 1 && idx <= 6) skip_listed_decodes();

  if (idx == 6) {                              // CQ: same as Call CQ but keep dx
    tx_even = radio->ft8_tx_even;
    prepared_msg[0] = '\0';
    progress();
    dx_call[0] = dx_grid[0] = '\0';
    state = ST_CALLING_CQ;
    msg_cq();
    snprintf(status, sizeof(status), "Calling CQ");
    return;
  }
  if (dx_call[0] == '\0') {
    snprintf(status, sizeof(status), "Pick a station first");
    return;
  }
  // A report picked by hand before one was measured: the placeholder is what
  // goes out, so it is what is logged as sent.
  if (!sent_ok) { sent_report = -15; sent_ok = TRUE; }
  prepared_msg[0] = '\0';
  progress();
  switch (idx) {
    case 1: state = ST_ANS_SENT_GRID;    msg_grid();    break;
    case 2: state = ST_CQ_SENT_REPORT;   msg_report();  break;
    case 3: state = ST_ANS_SENT_RREPORT; msg_rreport(); break;
    case 4: state = ST_CQ_SENT_RR73;     msg_rr73();    break;
    case 5: state = ST_ANS_SENT_73;      msg_73();      break;
    default: return;
  }
  snprintf(status, sizeof(status), "Tx%d -> %s", idx, dx_call);
}

// Queue an arbitrary free-text message (up to 13 chars, uppercased) and start
// repeating it each of our slots until halted.  Enables Tx.
void ft8_qso_send_free(const char *text) {
  if (text == NULL || text[0] == '\0') return;
  char msg[16];
  int j = 0;
  for (int i = 0; text[i] && j < 13; i++) msg[j++] = (char)g_ascii_toupper(text[i]);
  msg[j] = '\0';
  prepared_msg[0] = '\0';
  progress();
  state = ST_FREE;
  tx_enabled = TRUE;
  set_pending("%s", msg);
  snprintf(status, sizeof(status), "Free: %s", msg);
}
