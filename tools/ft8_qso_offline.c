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
 * Headless harness for the FT8/FT4 auto-QSO state machine (ft8_qso.c).
 *
 * ft8_offline proves the decoder and the transmitter; nothing proved what the
 * QSO engine SENDS in answer to what it hears, and that is where a QSO is won
 * or lost: a dropped final 73, a reply keyed on top of the station it answers,
 * a sign-off logged twice or never.  Here the engine runs against a scripted
 * band, slot by slot: a mock decoder hands it decodes under a slot label, a
 * mock transmitter keys whatever was armed on the next slot of that parity and
 * records what went out, and the ADIF log is read back from a scratch HOME.
 *
 * ft8_qso.c is #included, so its poll (qso_poll) is driven directly and no
 * GLib main loop or timer is involved.  Everything it calls outside itself is
 * stubbed below.
 *
 *   make ft8-qso-offline && ./ft8_qso_offline --selftest
 */

#include "ft8_qso.c"
#include "ft8_logbook.h"

#include <stdlib.h>
#include <glib/gstdio.h>

RADIO *radio = NULL;

static int failures = 0;
static void check(gboolean ok, const char *fmt, ...) {
  va_list ap;
  va_start(ap, fmt);
  printf("  %s ", ok ? "ok  " : "FAIL");
  vprintf(fmt, ap);
  printf("\n");
  va_end(ap);
  if (!ok) failures++;
}

// ---- stubs for what ft8_qso.c reaches outside itself -----------------------
static int m_tx_mode = DIGU;
int transmitter_get_mode(TRANSMITTER *tx) { (void)tx; return m_tx_mode; }
static long long m_dial = 14074000;
long long receiver_tuned_frequency(RECEIVER *rx) { (void)rx; return m_dial; }
static int udp_logged = 0;
static long long udp_tx_hz = 0;
// What the live send put on the wire, so a resend from the log can be held to it.
static uint8_t udp_msg[1400];
static int udp_msg_len = 0;
static char udp_rec[640];
void ft8_udp_log(const WSJTX_QSO_INFO *q, const char *rec) {
  udp_tx_hz = q->tx_hz; udp_logged++;
  udp_msg_len = wsjtx_qso_logged(udp_msg, sizeof(udp_msg), "MacHPSDR", q);
  g_strlcpy(udp_rec, rec, sizeof(udp_rec));
}
int ft8_dxcc_entity(const char *call) { (void)call; return -1; }
const char *ft8_dxcc_name(int ent) { (void)ent; return NULL; }

// ---- mock decoder: one slot's list, as ft8_decoder_get_decodes() gives it --
static FT8_DECODE m_dec[64];
static int  m_n = 0;
static char m_utc[8] = "";

int ft8_decoder_get_decodes(FT8_DECODE *out, int max, char *utc7) {
  int n = m_n < max ? m_n : max;
  memcpy(out, m_dec, sizeof(FT8_DECODE) * (size_t)n);
  if (utc7) memcpy(utc7, m_utc, sizeof(m_utc));
  return n;
}

static void slot_label(char *out, int slot) {   // FT8: 15 s slots from 00:00:00
  int sod = slot * 15;
  snprintf(out, 8, "%02d%02d%02d", sod / 3600, (sod / 60) % 60, sod % 60);
}

// ---- mock transmitter ------------------------------------------------------
static gboolean m_have_wave = FALSE, m_armed = FALSE, m_arm_even = FALSE;
static gboolean m_active = FALSE, m_over_even = FALSE;
static gboolean m_early = TRUE;          // inside the late-start window of the slot
static char m_wave[32] = "", m_onair[32] = "";
static char sent[32][32];
static int  sent_slot[32];
static int  n_sent = 0;
static int  cur_slot = 0;

gboolean ft8_tx_prepare(const char *text, float off) {
  (void)off;
  if (m_active) return FALSE;
  g_strlcpy(m_wave, text, sizeof(m_wave));
  m_have_wave = TRUE;
  return TRUE;
}
gboolean ft8_tx_replace(const char *text, float off, gboolean tx_even) {
  (void)off;
  if (!m_active || !m_early || tx_even != m_over_even) return FALSE;
  g_strlcpy(m_onair, text, sizeof(m_onair));
  g_strlcpy(m_wave, text, sizeof(m_wave));
  return TRUE;
}
void ft8_tx_arm(gboolean even) { if (m_have_wave) { m_armed = TRUE; m_arm_even = even; } }
void ft8_tx_disarm(void) { m_armed = FALSE; m_active = FALSE; }
gboolean ft8_tx_active(void) { return m_active; }

// ---- the band, slot by slot -------------------------------------------------
static void step(void) { qso_poll(NULL); }

// A slot begins: key up if something is armed for its parity.  `early` says
// whether what follows (decodes, operator actions) still lands inside the
// late-start window, where a replace is possible.
static void begin_slot(int slot, gboolean early) {
  cur_slot = slot;
  m_early = TRUE;
  if (m_armed && ((slot % 2) == 0) == m_arm_even) {
    m_armed = FALSE;
    m_active = TRUE;
    m_over_even = (slot % 2) == 0;
    g_strlcpy(m_onair, m_wave, sizeof(m_onair));
  }
  step();
  m_early = early;
}
static void end_over(void) {
  if (m_active && n_sent < 32) {
    g_strlcpy(sent[n_sent], m_onair, sizeof(sent[0]));
    sent_slot[n_sent++] = cur_slot;
  }
  m_active = FALSE;
  step();
}
// One slot of ours with nothing heard in it.
static void our_slot(int slot) { begin_slot(slot, TRUE); end_over(); }

// A decode of `slot` reaches the engine.
static FT8_DECODE *hear(int slot, const char *to, const char *de, const char *extra, float snr) {
  char utc[8];
  slot_label(utc, slot);
  if (strcmp(utc, m_utc) != 0) { m_n = 0; g_strlcpy(m_utc, utc, sizeof(m_utc)); }
  FT8_DECODE *d = &m_dec[m_n++];
  memset(d, 0, sizeof(*d));
  g_strlcpy(d->utc, utc, sizeof(d->utc));
  g_strlcpy(d->call_to, to, sizeof(d->call_to));
  g_strlcpy(d->call_de, de, sizeof(d->call_de));
  g_strlcpy(d->extra, extra, sizeof(d->extra));
  snprintf(d->text, sizeof(d->text), "%s %s %s", to, de, extra);
  d->snr = snr;
  d->freq = 1500.0f;
  step();
  return d;
}

// ---- the log ----------------------------------------------------------------
static char log_path[512];

static char *read_log(void) {
  char *txt = NULL;
  if (!g_file_get_contents(log_path, &txt, NULL, NULL)) return g_strdup("");
  return txt;
}
static int count_str(const char *hay, const char *needle) {
  int n = 0;
  for (const char *p = hay; (p = strstr(p, needle)) != NULL; p += strlen(needle)) n++;
  return n;
}

static void reset_band(void) {
  ft8_qso_halt();
  step();
  m_n = 0; m_utc[0] = '\0';
  m_have_wave = m_armed = m_active = FALSE;
  m_wave[0] = m_onair[0] = '\0';
  n_sent = 0;
  auto_seq = TRUE;
  g_unlink(log_path);
  udp_logged = 0;
  radio->ft8_tx_even = TRUE;
}

static gboolean sent_is(int i, const char *msg, int slot) {
  return i < n_sent && strcmp(sent[i], msg) == 0 && sent_slot[i] == slot;
}
static void dump_sent(void) {
  for (int i = 0; i < n_sent; i++) printf("      slot %2d  %s\n", sent_slot[i], sent[i]);
}

// ---- scenarios --------------------------------------------------------------

// Answering a CQ, everything on time.
static void case_answer(void) {
  printf("\nAnswer a CQ: grid, R-report, 73, logged once\n");
  reset_band();
  FT8_DECODE *cq = hear(0, "CQ", "DX1AA", "KP20", -5.0f);
  ft8_qso_answer(cq);
  step();
  our_slot(1);
  hear(2, "TF1A", "DX1AA", "-07", -3.2f);
  our_slot(3);
  hear(4, "TF1A", "DX1AA", "RR73", -3.0f);
  our_slot(5);
  dump_sent();
  check(n_sent == 3, "three overs (%d)", n_sent);
  check(sent_is(0, "DX1AA TF1A HP94", 1), "Tx1 in slot 1, opposite the CQ");
  check(sent_is(1, "DX1AA TF1A R-03", 3), "R-report in slot 3, report from the measured SNR");
  check(sent_is(2, "DX1AA TF1A 73", 5), "73 in slot 5");
  check(state == ST_IDLE, "idle after the 73");
  char *log = read_log();
  check(count_str(log, "<CALL:5>DX1AA") == 1, "logged once");
  check(strstr(log, "<RST_RCVD:3>-07") && strstr(log, "<RST_SENT:3>-03"), "both reports logged");
  check(strstr(log, "<GRIDSQUARE:4>KP20") != NULL, "grid from the CQ logged");
  check(strstr(log, "<FREQ:9>14.075500") != NULL, "frequency is the listened dial + Tx offset");
  g_free(log);
}

// A QSO through QO-100: the receiver listens on the 10489 MHz downlink, but the
// contact is filed under its 13cm UPLINK, with the downlink as the RX side.  It
// went out as BAND absent and FREQ 10489.5 MHz, which a logger keeping kHz in 32
// bits stored as 4294967.3.
static void case_qo100(void) {
  printf("\nQO-100: logged at the uplink (13cm), downlink as FREQ_RX/BAND_RX\n");
  reset_band();
  m_dial = 10489540000LL;
  FT8_DECODE *cq = hear(0, "CQ", "DX1AA", "KP20", -5.0f);
  ft8_qso_answer(cq);
  step();
  our_slot(1);
  hear(2, "TF1A", "DX1AA", "-07", -3.2f);
  our_slot(3);
  hear(4, "TF1A", "DX1AA", "RR73", -3.0f);
  our_slot(5);
  m_dial = 14074000;
  char *log = read_log();
  printf("      %s", log);
  check(strstr(log, "<BAND:4>13cm") != NULL, "BAND is the uplink's 13cm");
  check(strstr(log, "<FREQ:11>2400.041500") != NULL, "FREQ is the uplink + Tx offset");
  check(strstr(log, "<BAND_RX:3>3cm") != NULL, "BAND_RX is the downlink's 3cm");
  check(strstr(log, "<FREQ_RX:12>10489.541500") != NULL, "FREQ_RX is the downlink + Tx offset");
  check(strstr(log, "<PROP_MODE:3>SAT") && strstr(log, "<SAT_NAME:6>QO-100"), "satellite fields");
  check(udp_tx_hz == 2400041500LL, "the network logger gets the uplink (%lld)", udp_tx_hz);
  g_free(log);
  // Reading the log back keys the contact under 13cm, the band the panel asks
  // about while listening on the downlink (DXCC is stubbed, so check the parse).
  check(band_parse("13cm") == -13 && band_parse("13CM") == -13 && band_parse("20M") == 20,
        "BAND spellings parse back to their codes");
  check(band_from_hz(ft8_qso_log_hz(10489540000LL)) == -13, "downlink maps to the 13cm key");
  check(ft8_qso_log_hz(14074000) == 14074000, "HF is untouched");
}

// The RR73 is decoded only after our slot began, too late to replace the
// R-report repeat already on the air: the 73 must still go out, next cycle.
static void case_late_rr73(void) {
  printf("\nRR73 decoded too late to replace the over on the air\n");
  reset_band();
  FT8_DECODE *cq = hear(0, "CQ", "DX1AA", "KP20", -5.0f);
  ft8_qso_answer(cq);
  step();
  our_slot(1);
  hear(2, "TF1A", "DX1AA", "-07", -3.0f);
  our_slot(3);
  begin_slot(5, FALSE);                            // repeat of R-03 keyed...
  hear(4, "TF1A", "DX1AA", "RR73", -3.0f);         // ...then the RR73 decodes
  end_over();
  check(state != ST_IDLE, "not idle: the over that ended was the R-report, not the 73");
  our_slot(7);
  dump_sent();
  check(sent_is(2, "DX1AA TF1A R-03", 5), "slot 5 carried the stale R-report");
  check(sent_is(3, "DX1AA TF1A 73", 7), "the 73 went out in slot 7");
  check(n_sent == 4 && state == ST_IDLE, "then idle, nothing more (%d overs)", n_sent);
  char *log = read_log();
  check(count_str(log, "<CALL:5>DX1AA") == 1, "logged once");
  g_free(log);
}

// The same reply decided inside the late-start window replaces the over.
static void case_early_rr73(void) {
  printf("\nRR73 decoded early in our slot: the 73 replaces the over\n");
  reset_band();
  FT8_DECODE *cq = hear(0, "CQ", "DX1AA", "KP20", -5.0f);
  ft8_qso_answer(cq);
  step();
  our_slot(1);
  hear(2, "TF1A", "DX1AA", "-07", -3.0f);
  our_slot(3);
  begin_slot(5, TRUE);
  hear(4, "TF1A", "DX1AA", "RR73", -3.0f);
  end_over();
  dump_sent();
  check(sent_is(2, "DX1AA TF1A 73", 5), "the 73 went out in slot 5");
  check(n_sent == 3 && state == ST_IDLE, "idle after it (%d overs)", n_sent);
}

// Calling CQ: a previous partner's 73 already listed is not answered; a caller
// gets a report, the roger an RR73, the 73 ends it.
static void case_cq(void) {
  printf("\nCall CQ: the last partner's 73 is not a caller; report, RR73, 73\n");
  reset_band();
  hear(1, "TF1A", "OLD1X", "73", -1.0f);
  ft8_qso_start_cq();
  step();
  our_slot(2);
  hear(3, "TF1A", "DX3CC", "JO20", -12.4f);
  our_slot(4);
  hear(5, "TF1A", "DX3CC", "R-08", -11.0f);
  our_slot(6);
  hear(7, "TF1A", "DX3CC", "73", -11.0f);
  dump_sent();
  check(sent_is(0, "CQ TF1A HP94", 2), "CQ in slot 2");
  check(sent_is(1, "DX3CC TF1A -12", 4), "report to the caller, not to OLD1X");
  check(sent_is(2, "DX3CC TF1A RR73", 6), "RR73 on the roger");
  check(state == ST_IDLE, "idle on the 73");
  char *log = read_log();
  check(count_str(log, "<CALL:5>DX3CC") == 1 && !strstr(log, "OLD1X"), "DX3CC logged once, OLD1X never");
  check(strstr(log, "<RST_RCVD:3>-08") && strstr(log, "<RST_SENT:3>-12"), "both reports logged");
  g_free(log);
}

// Enable Tx with no QSO under way calls CQ; with no callsign it refuses and
// stays off.
static void case_enable_calls_cq(void) {
  printf("\nEnable Tx from idle: calls CQ (and refuses with no callsign)\n");
  reset_band();
  hear(1, "TF1A", "OLD1X", "73", -1.0f);
  ft8_qso_set_tx_enabled(TRUE);
  step();
  our_slot(2);
  our_slot(4);
  dump_sent();
  check(state == ST_CALLING_CQ && tx_enabled, "calling CQ with Tx enabled");
  check(sent_is(0, "CQ TF1A HP94", 2) && sent_is(1, "CQ TF1A HP94", 4),
        "CQ in slots 2 and 4, OLD1X's 73 not answered");

  reset_band();
  char keep[sizeof(radio->station_call)];
  g_strlcpy(keep, radio->station_call, sizeof(keep));
  radio->station_call[0] = '\0';
  ft8_qso_set_tx_enabled(TRUE);
  step();
  our_slot(2);
  check(state == ST_IDLE && !tx_enabled && n_sent == 0, "no callsign: stays idle, Tx off");
  check(strstr(status, "callsign") != NULL, "and says why (\"%s\")", status);
  g_strlcpy(radio->station_call, keep, sizeof(radio->station_call));
}

// A caller who skips Tx1 and sends a report straight away gets the roger.
static void case_cq_direct_report(void) {
  printf("\nCall CQ, answered straight with a report: roger-report, 73\n");
  reset_band();
  ft8_qso_start_cq();
  step();
  our_slot(2);
  hear(3, "TF1A", "DX4DD", "-03", 0.2f);
  our_slot(4);
  hear(5, "TF1A", "DX4DD", "RR73", 0.0f);
  our_slot(6);
  dump_sent();
  check(sent_is(1, "DX4DD TF1A R+00", 4), "R+00: a 0 dB report is a report, not 'unknown'");
  check(sent_is(2, "DX4DD TF1A 73", 6), "73 on the RR73");
  check(state == ST_IDLE, "idle");
  char *log = read_log();
  check(strstr(log, "<RST_SENT:3>+00") && strstr(log, "<RST_RCVD:3>-03"), "reports logged");
  g_free(log);
}

// Answering a station while our CQ is on the air in the OTHER parity must not
// swap the answer into that over: it would go out on top of the station.
static void case_parity(void) {
  printf("\nAnswer picked during a CQ over of the wrong parity\n");
  reset_band();
  FT8_DECODE *cq = hear(0, "CQ", "DX2BB", "IO91", -9.0f);
  FT8_DECODE copy = *cq;
  ft8_qso_start_cq();                      // even slots, like the station
  step();
  begin_slot(2, TRUE);                     // our CQ is on the air, early
  ft8_qso_answer(&copy);                   // station heard in an even slot
  step();
  end_over();
  our_slot(3);
  dump_sent();
  check(sent_is(0, "CQ TF1A HP94", 2), "slot 2 kept the CQ");
  check(sent_is(1, "DX2BB TF1A HP94", 3), "the answer went out in odd slot 3");
}

// With Auto Seq off the operator picks every message, and the QSO is still
// logged — once, with the report the partner sent — and an RR73 is not a grid.
static void case_manual(void) {
  printf("\nAuto Seq off: Tx picked by hand, logged once on the 73\n");
  reset_band();
  auto_seq = FALSE;
  FT8_DECODE *d = hear(0, "TF1A", "DX5EE", "RR73", -6.0f);   // clicked a sign-off row
  ft8_qso_answer(d);
  step();
  check(dx_grid[0] == '\0', "RR73 not taken for a grid (dx_grid '%s')", dx_grid);
  our_slot(1);
  hear(2, "TF1A", "DX5EE", "-10", -6.0f);
  check(strcmp(pending_msg, "DX5EE TF1A HP94") == 0, "no auto advance (%s)", pending_msg);
  ft8_qso_select_tx(3);
  our_slot(3);
  hear(4, "TF1A", "DX5EE", "RR73", -6.0f);
  ft8_qso_select_tx(5);
  our_slot(5);
  check(state == ST_IDLE, "idle after the hand-picked 73");
  ft8_qso_select_tx(5);                    // the partner repeats RR73: 73 again
  ft8_qso_set_tx_enabled(TRUE);            // the QSO's end disabled Tx, as WSJT-X does
  step();
  our_slot(7);
  dump_sent();
  check(sent_is(3, "DX5EE TF1A 73", 7), "73 repeated by hand");
  char *log = read_log();
  check(count_str(log, "<CALL:5>DX5EE") == 1, "logged once (%d)", count_str(log, "<CALL:5>DX5EE"));
  check(strstr(log, "<RST_RCVD:3>-10") != NULL, "report received logged");
  check(strstr(log, "GRIDSQUARE") == NULL, "no grid logged");
  g_free(log);
}

// An unanswered call gives up after WATCHDOG_CYCLES overs.
static void case_no_reply(void) {
  printf("\nNo reply: stop after %d overs\n", WATCHDOG_CYCLES);
  reset_band();
  FT8_DECODE *cq = hear(0, "CQ", "DX1AA", "KP20", -5.0f);
  ft8_qso_answer(cq);
  step();
  for (int s = 1; s < 30; s += 2) our_slot(s);
  check(n_sent == WATCHDOG_CYCLES, "%d overs", n_sent);
  check(state == ST_IDLE, "idle");
  char *log = read_log();
  check(log[0] == '\0', "nothing logged");
  g_free(log);
}

// Enable Tx outside DIGU refuses rather than keying the microphone.
static void case_not_digu(void) {
  printf("\nTransmitter not in DIGU: never armed\n");
  reset_band();
  m_tx_mode = USB;
  FT8_DECODE *cq = hear(0, "CQ", "DX1AA", "KP20", -5.0f);
  ft8_qso_answer(cq);
  step();
  our_slot(1);
  check(n_sent == 0 && !tx_enabled, "nothing sent, Tx disabled");
  m_tx_mode = DIGU;
}

// Clear DX: mid-QSO it stops Tx and empties Tx1..Tx5; Halt keeps the partner.
static void case_clear(void) {
  printf("\nClear DX: Tx stops, partner and Tx1..Tx5 forgotten; Halt keeps them\n");
  reset_band();
  FT8_DECODE *cq = hear(0, "CQ", "DX1AA", "KP20", -5.0f);
  ft8_qso_answer(cq);
  step();
  our_slot(1);
  char m[6][32];
  ft8_qso_halt();
  ft8_qso_messages(m);
  check(!tx_enabled && strcmp(ft8_qso_dx_call(), "DX1AA") == 0 && m[0][0] != '\0',
        "Halt: Tx off, DX1AA and Tx1 kept");
  ft8_qso_answer(cq);
  step();
  ft8_qso_clear();
  int q = ft8_qso_messages(m);
  gboolean blank = TRUE;
  for (int i = 0; i < 5; i++) if (m[i][0]) blank = FALSE;
  check(!tx_enabled && !ft8_qso_active() && ft8_qso_dx_call()[0] == '\0',
        "Clear: Tx off, idle, no DX");
  check(blank && q == 0 && ft8_qso_next_tx()[0] == '\0', "Clear: Tx1..Tx5 blank, nothing queued");
  int before = n_sent;
  our_slot(3);
  check(n_sent == before, "Clear: nothing goes out in the next slot");
  ft8_qso_set_tx_enabled(TRUE);
  ft8_qso_messages(m);
  check(strcmp(ft8_qso_next_tx(), m[5]) == 0, "Enable Tx after Clear calls CQ");
}

// Configure -> QSO Log resends a QSO from ft8_log.adi.  What it sends must be
// what the live send sent, byte for byte -- the logger cannot tell them apart,
// and a field the read-back lost would be a different QSO in the logger.
static void resend_matches(const char *what) {
  GPtrArray *a = ft8_logbook_load(log_path);
  check(a->len > 0, "%s: the log reads back (%u records)", what, a->len);
  if (a->len == 0) { g_ptr_array_unref(a); return; }
  FT8_LOG_ENTRY *e = g_ptr_array_index(a, a->len - 1);
  WSJTX_QSO_INFO q;
  ft8_logbook_qso_info(e, radio->station_call, radio->station_grid, &q);
  uint8_t buf[1400];
  int n = wsjtx_qso_logged(buf, sizeof(buf), "MacHPSDR", &q);
  check(n > 0 && n == udp_msg_len && memcmp(buf, udp_msg, (size_t)n) == 0,
        "%s: the resent QSO Logged equals the live one (%d/%d bytes)", what, n, udp_msg_len);
  char live[640];
  g_strlcpy(live, udp_rec, sizeof(live));
  g_strchomp(live);
  check(strcmp(e->record, live) == 0, "%s: the resent ADIF record is the one logged", what);
  g_ptr_array_unref(a);
}

static void case_resend(void) {
  printf("\nQSO Log: a resend from the file reproduces the live send\n");
  reset_band();
  FT8_DECODE *cq = hear(0, "CQ", "DX1AA", "KP20", -5.0f);
  ft8_qso_answer(cq);
  step();
  our_slot(1);
  hear(2, "TF1A", "DX1AA", "-07", -3.0f);
  our_slot(3);
  hear(4, "TF1A", "DX1AA", "RR73", -3.0f);
  our_slot(5);
  resend_matches("HF");

  reset_band();
  m_dial = 10489540000LL;
  cq = hear(0, "CQ", "DX2BB", "JO21", -5.0f);
  ft8_qso_answer(cq);
  step();
  our_slot(1);
  hear(2, "TF1A", "DX2BB", "-11", -3.0f);
  our_slot(3);
  hear(4, "TF1A", "DX2BB", "RR73", -3.0f);
  our_slot(5);
  m_dial = 14074000;
  resend_matches("QO-100");
}

// A file the operator edited, or another program wrote, is a supported input.
static void case_logbook_parse(void) {
  printf("\nQSO Log: a foreign ADIF parses, a bad one does not overrun\n");
  const char *doc =
    "Exported by something\n<ADIF_VER:5>3.1.4 <PROGRAMID:4>Test <call:5>XX9XX <EOH>\n"
    "<call:5>ab1cd <mode:4>MFSK <submode:3>FT4 <qso_date:8>20261221 <time_on:4>2359\n"
    "<time_off:6>000130 <band:3>20m <freq:9>14.080000 <gridsquare:4>FN42 <eor>\n"
    "<CALL:4>EF2G <QSO_DATE:8>20261399 <TIME_ON:6>120000 <EOR>\n"
    "<MODE:3>FT8 <EOR>\n"
    "<CALL:4>GH3I <FREQ:3>nan <QSO_DATE:8>20261222 <TIME_ON:6>101500 <EOR>\n"
    "<CALL:200>JK4L";
  GPtrArray *a = ft8_logbook_parse(doc);
  check(a->len == 3, "three records: the header and the call-less one are not QSOs (%u)", a->len);
  if (a->len == 3) {
    FT8_LOG_ENTRY *e = g_ptr_array_index(a, 0);
    check(strcmp(e->call, "AB1CD") == 0 && strcmp(e->band, "20M") == 0, "call and band upper-cased");
    check(strcmp(e->mode, "FT4") == 0, "MFSK/FT4 lists as FT4 (%s)", e->mode);
    check(e->freq_hz == 14080000LL && strcmp(e->grid, "FN42") == 0, "frequency and grid");
    check(e->time_on == 1797897540 && e->time_off == e->time_on + 150,
          "times in UTC; TIME_OFF past midnight is the next day (%lld, +%lld)",
          (long long)e->time_on, (long long)(e->time_off - e->time_on));
    FT8_LOG_ENTRY *bad = g_ptr_array_index(a, 1);
    check(bad->time_on == 0, "an impossible date is undated, not normalised");
    FT8_LOG_ENTRY *nan = g_ptr_array_index(a, 2);
    check(nan->freq_hz == 0 && nan->time_on != 0, "FREQ \"nan\" is no frequency");
    time_t now = nan->time_on + 1800;
    check(ft8_logbook_in_window(nan, now, 3600) && !ft8_logbook_in_window(e, now, 3600),
          "the last-hour window keeps only the recent QSO");
    check(ft8_logbook_in_window(e, now, 7L * 24 * 3600), "the 7-day window keeps both");
    check(!ft8_logbook_in_window(bad, now, 30L * 24 * 3600) && ft8_logbook_in_window(bad, now, 0),
          "an undated QSO shows only under All time");
  }
  g_ptr_array_unref(a);
  GPtrArray *none = ft8_logbook_load("/nonexistent/ft8_log.adi");
  check(none->len == 0, "a missing file is an empty log");
  g_ptr_array_unref(none);
}

int main(int argc, char **argv) {
  (void)argc; (void)argv;
  // A scratch HOME: the engine reads and appends ~/.local/share/machpsdr/ft8_log.adi.
  char *home = g_dir_make_tmp("ft8qso-XXXXXX", NULL);
  if (!home) { fprintf(stderr, "no temp dir\n"); return 1; }
  g_setenv("HOME", home, TRUE);
  char *dir = g_build_filename(home, ".local", "share", "machpsdr", NULL);
  g_mkdir_with_parents(dir, 0700);
  snprintf(log_path, sizeof(log_path), "%s/ft8_log.adi", dir);

  radio = g_new0(RADIO, 1);
  radio->can_transmit = TRUE;
  radio->transmitter = g_new0(TRANSMITTER, 1);
  radio->active_receiver = g_new0(RECEIVER, 1);
  radio->ft8_tx_offset = 1500;
  radio->ft8_tx_even = TRUE;
  g_strlcpy(radio->station_call, "TF1A", sizeof(radio->station_call));
  g_strlcpy(radio->station_grid, "HP94", sizeof(radio->station_grid));
  worked_load();

  case_answer();
  case_qo100();
  case_resend();
  case_logbook_parse();
  case_late_rr73();
  case_early_rr73();
  case_cq();
  case_enable_calls_cq();
  case_cq_direct_report();
  case_parity();
  case_manual();
  case_no_reply();
  case_not_digu();
  case_clear();

  g_unlink(log_path);
  g_rmdir(dir);
  g_free(dir);
  char *d1 = g_build_filename(home, ".local", "share", NULL);
  char *d2 = g_build_filename(home, ".local", NULL);
  g_rmdir(d1); g_rmdir(d2); g_rmdir(home);
  g_free(d1); g_free(d2); g_free(home);

  printf("\n%s: %d failure(s)\n", failures ? "FAIL" : "PASS", failures);
  return failures ? 1 : 0;
}
