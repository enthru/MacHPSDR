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

/*
 * Headless FT8/FT4 harness: a synthesised band -- known messages, in known
 * slots, at known offsets and levels -- fed into ft8_decoder.c the way the RX
 * audio thread feeds it, and scored against what was transmitted.
 *
 * What it is FOR.  The decoder does not cut the audio at UTC slot boundaries:
 * it decodes the most recent slot-length window every 2 s (1 s for FT4), so a
 * recording that is not aligned to real UTC still decodes.  Every complete
 * transmission therefore lands in TWO OR THREE consecutive windows, and each of
 * them decodes it again -- which is how the same message came to be listed
 * under two consecutive slot labels, the earlier row carrying a truncated
 * view's wrong dt and a fabricated SNR.  Nothing in the tree could see that:
 * FT8 had no offline test of any kind, and the fault only appears when several
 * windows in a row are decoded against a real clock.
 *
 * So this harness asserts the three properties that overlap makes non-obvious:
 *   - every transmission is reported EXACTLY ONCE, however many windows saw it;
 *   - it is reported under the slot it was SENT in, not the one the decoder
 *     happened to be in when the window closed (the QSO engine answers in the
 *     opposite slot to the one it read, so a label one slot late inverts it);
 *   - dt and SNR are measured against that slot, not against the window.
 * Plus the negative control every decoder here needs: band noise alone must
 * decode to nothing.
 *
 * It carries its own GFSK modulator (the same shape as ft8_encoder.c's, which
 * cannot be linked -- it is wired into the TX chain and the global RADIO), for
 * the reason wefax_offline does: a modulator built from the format's own
 * numbers catches the decoder drifting off the convention it was built to.
 *
 * The decoder is driven through two seams it exposes for this file alone:
 * ft8_decoder_set_clock() (a minute of audio is fed in a fraction of a second,
 * and the wall clock would put every window in the same slot) and
 * ft8_decoder_sync() (feed at full speed without windows being skipped as busy).
 *
 *   make ft8-offline && ./ft8_offline --selftest
 */

#include <stdio.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include "time_compat.h"   // <time.h> + gmtime_r() on Windows
#include <glib.h>

#include <ft8/message.h>
#include <ft8/encode.h>
#include <ft8/constants.h>

#include <gtk/gtk.h>
#include "discovered.h"
#include "adc.h"
#include "dac.h"
#include "receiver.h"
#include "transmitter.h"
#include "wideband.h"
#include "radio.h"

#include "ft8_decoder.h"
#include "ft8_encoder.h"
#include "ft8_pskreporter.h"
#include "wsjtx_wire.h"

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

#define AUDIO_RATE 48000
#define FEED_BLOCK 1024

// PSK Reporter is a network client wired to the global RADIO; the decoder calls
// it on every publication, so the harness supplies the symbol.  Counted, so the
// "spotted three times per slot" half of the duplicate fault is measured too.
static int reported = 0;
void ft8_pskreporter_report(const FT8_DECODE *decodes, int n, time_t slot_time) {
  (void)decodes; (void)slot_time;
  reported += n;
}

// ---- fake clock ------------------------------------------------------------
// UTC seconds of the first sample fed.  Divisible by 15 (and by 7.5), so scene
// second 0 is a slot boundary and the expected labels are arithmetic.
#define BASE_EPOCH 1788000000.0
static gint64 fake_us = 0;
static gint64 fake_clock(void) { return fake_us; }

// ---- GFSK modulator (same construction as ft8_encoder.c) -------------------
#define GFSK_CONST_K 5.336446f            // pi * sqrt(2 / ln(2))

static void gfsk_pulse(int n_spsym, float bt, float *pulse) {
  for (int i = 0; i < 3 * n_spsym; i++) {
    float t = i / (float)n_spsym - 1.5f;
    pulse[i] = (erff(GFSK_CONST_K * bt * (t + 0.5f)) -
                erff(GFSK_CONST_K * bt * (t - 0.5f))) / 2.0f;
  }
}

// Synthesize n_sym tones at f0 Hz into wave[] (n_sym*nsps samples).
static void synth_gfsk(const uint8_t *sym, int n_sym, int nsps, float bt,
                       float f0, float ampl, float *wave) {
  const int   n_wave = n_sym * nsps;
  const float dphi_peak = 2.0f * (float)M_PI / nsps;      // hmod = 1
  float *dphi  = g_malloc0(sizeof(float) * (n_wave + 2 * nsps));
  float *pulse = g_malloc(sizeof(float) * 3 * nsps);
  gfsk_pulse(nsps, bt, pulse);

  for (int i = 0; i < n_wave + 2 * nsps; i++)
    dphi[i] = 2.0f * (float)M_PI * f0 / AUDIO_RATE;
  for (int i = 0; i < n_sym; i++)
    for (int j = 0; j < 3 * nsps; j++)
      dphi[j + i * nsps] += dphi_peak * sym[i] * pulse[j];
  for (int j = 0; j < 2 * nsps; j++) {
    dphi[j] += dphi_peak * pulse[nsps + j] * sym[0];
    dphi[j + n_sym * nsps] += dphi_peak * pulse[j] * sym[n_sym - 1];
  }

  float phi = 0.0f;
  for (int k = 0; k < n_wave; k++) {
    wave[k] = ampl * sinf(phi);
    phi = fmodf(phi + dphi[k + nsps], 2.0f * (float)M_PI);
  }
  int n_ramp = nsps / 8;
  for (int i = 0; i < n_ramp; i++) {
    float env = (1.0f - cosf(2.0f * (float)M_PI * i / (2 * n_ramp))) / 2.0f;
    wave[i] *= env;
    wave[n_wave - 1 - i] *= env;
  }
  g_free(dphi);
  g_free(pulse);
}

// Add one transmission to the scene at sample position `at`.  Returns FALSE if
// the text cannot be encoded.
static gboolean add_tx(float *scene, long n_scene, long at, const char *text,
                       float f0, float ampl, int ft4) {
  ftx_message_t msg;
  ftx_message_init(&msg);
  if (ftx_message_encode(&msg, NULL, text) != FTX_MESSAGE_RC_OK) {
    fprintf(stderr, "ft8_offline: cannot encode '%s'\n", text);
    return FALSE;
  }
  int   n_sym = ft4 ? FT4_NN : FT8_NN;
  int   nsps  = ft4 ? 2304 : 7680;             // 48000 * symbol period
  float bt    = ft4 ? 1.0f : 2.0f;
  uint8_t tones[FT4_NN > FT8_NN ? FT4_NN : FT8_NN];
  if (ft4) ft4_encode(msg.payload, tones);
  else     ft8_encode(msg.payload, tones);

  long  n_wave = (long)n_sym * nsps;
  float *wave = g_malloc(sizeof(float) * n_wave);
  synth_gfsk(tones, n_sym, nsps, bt, f0, ampl, wave);
  for (long i = 0; i < n_wave && at + i < n_scene; i++) scene[at + i] += wave[i];
  g_free(wave);
  return TRUE;
}

// Reproducible white noise (Box-Muller over a fixed-seed LCG).
static uint32_t rng_state = 12345u;
static float rnd_uniform(void) {
  rng_state = rng_state * 1664525u + 1013904223u;
  return (float)((rng_state >> 8) & 0xFFFFFFu) / 16777216.0f;
}
static void add_noise(float *scene, long n, float sigma) {
  for (long i = 0; i < n; i += 2) {
    float u1 = rnd_uniform(), u2 = rnd_uniform();
    if (u1 < 1e-7f) u1 = 1e-7f;
    float r = sigma * sqrtf(-2.0f * logf(u1));
    scene[i] += r * cosf(2.0f * (float)M_PI * u2);
    if (i + 1 < n) scene[i + 1] += r * sinf(2.0f * (float)M_PI * u2);
  }
}

// ---- what came back --------------------------------------------------------
// The same (utc, count) merge every consumer of the decoder does: the published
// list GROWS within a slot, so what is new is the entries past the count last
// taken.  Collecting it this way is half the point -- a duplicate published
// under a second slot label shows up here as a second row.
typedef struct {
  char  utc[8];
  float snr, dt, freq;
  char  text[40];
} SEEN;
static SEEN seen[512];
static int  n_seen = 0;
static char disp_utc[8] = "";
static int  disp_n = 0;

static void collect(void) {
  FT8_DECODE d[64];
  char utc[8] = "";
  int n = ft8_decoder_get_decodes(d, 64, utc);
  int first = (strcmp(utc, disp_utc) == 0) ? disp_n : 0;
  if (n <= first || !utc[0]) return;
  g_strlcpy(disp_utc, utc, sizeof(disp_utc));
  disp_n = n;
  for (int i = first; i < n && n_seen < (int)(sizeof(seen)/sizeof(seen[0])); i++) {
    SEEN *s = &seen[n_seen++];
    g_strlcpy(s->utc, d[i].utc, sizeof(s->utc));
    g_strlcpy(s->text, d[i].text, sizeof(s->text));
    s->snr = d[i].snr; s->dt = d[i].dt; s->freq = d[i].freq;
  }
}

static void reset_collect(void) {
  n_seen = 0; disp_n = 0; disp_utc[0] = '\0'; reported = 0;
}

// Feed the scene to the decoder in RX-thread-sized blocks, decoding every
// window (no skips) and merging each publication as a consumer would.
static void feed(const float *scene, long n_scene) {
  gdouble blk[FEED_BLOCK * 2];
  for (long pos = 0; pos < n_scene; pos += FEED_BLOCK) {
    int nf = (int)((n_scene - pos < FEED_BLOCK) ? (n_scene - pos) : FEED_BLOCK);
    for (int i = 0; i < nf; i++) { blk[i*2] = scene[pos+i]; blk[i*2+1] = scene[pos+i]; }
    // The window is stamped with the time of its last sample.
    fake_us = (gint64)((BASE_EPOCH + (double)(pos + nf) / AUDIO_RATE) * 1e6);
    ft8_decoder_add_audio(blk, nf);
    ft8_decoder_sync();
    collect();
  }
}

// "hhmmss" of the slot beginning `slot` slots after the scene's first sample.
static void slot_label(char *out, int slot, double slot_len) {
  time_t t = (time_t)llround(BASE_EPOCH + slot * slot_len);
  struct tm tm;
  gmtime_r(&t, &tm);
  snprintf(out, 8, "%02d%02d%02d", tm.tm_hour, tm.tm_min, tm.tm_sec);
}

static int failures = 0;
static guint dup_after_case = 0;   // repeats suppressed during the last case
static void check(gboolean ok, const char *fmt, ...) {
  va_list ap; va_start(ap, fmt);
  char msg[256]; vsnprintf(msg, sizeof(msg), fmt, ap); va_end(ap);
  printf("  [%s] %s\n", ok ? "ok" : "FAIL", msg);
  if (!ok) failures++;
}

// Count how many collected rows carry this exact message text.
static int count_text(const char *text) {
  int c = 0;
  for (int i = 0; i < n_seen; i++) if (strcmp(seen[i].text, text) == 0) c++;
  return c;
}
// The row for `text` in slot label `utc`, or NULL.
static const SEEN *find(const char *text, const char *utc) {
  for (int i = 0; i < n_seen; i++)
    if (strcmp(seen[i].text, text) == 0 && strcmp(seen[i].utc, utc) == 0) return &seen[i];
  return NULL;
}

static void dump(void) {
  for (int i = 0; i < n_seen; i++)
    printf("      %s  %+5.1f dB  %+5.2f s  %6.1f Hz  %s\n",
           seen[i].utc, seen[i].snr, seen[i].dt, seen[i].freq, seen[i].text);
}

// ===========================================================================
// The tests
// ===========================================================================
// One transmission per slot per station, `n_slots` slots, slot k's waveform
// starting dt0 + k*dt_step seconds after its slot's nominal start (+0.5 s).
// A non-zero dt_step walks the start position across the decode-window grid,
// which is the only way to prove that no phase of it drops a transmission.
static int run_case(const char *name, int ft4, int n_slots,
                    double dt0, double dt_step, float sigma,
                    const char *msg_a, float freq_a, float amp_a,
                    const char *msg_b, float freq_b, float amp_b) {
  const double slot_len = ft4 ? 7.5 : 15.0;
  const double wave_len = ft4 ? FT4_NN * 0.048 : FT8_NN * 0.160;
  // Slot 0 is left empty so the ring is full before the first transmission, and
  // the scene runs a slot past the last one so a whole window can cover it.
  const int    first_slot = 1;
  const long   n_scene = (long)((n_slots + first_slot + 1) * slot_len * AUDIO_RATE);
  float *scene = g_malloc0(sizeof(float) * n_scene);

  printf("\n%s\n", name);
  add_noise(scene, n_scene, sigma);
  for (int k = 0; k < n_slots; k++) {
    long at = (long)(((first_slot + k) * slot_len + 0.5 + dt0 + k * dt_step) * AUDIO_RATE);
    if (!add_tx(scene, n_scene, at, msg_a, freq_a, amp_a, ft4)) return 1;
    if (msg_b && !add_tx(scene, n_scene, at, msg_b, freq_b, amp_b, ft4)) return 1;
  }

  reset_collect();
  ft8_decoder_set_protocol(ft4);
  ft8_decoder_set_enabled(FALSE);
  ft8_decoder_set_enabled(TRUE);       // clears the ring and the duplicate ring
  gint64 t0 = g_get_monotonic_time();
  feed(scene, n_scene);
  double secs = (g_get_monotonic_time() - t0) / 1e6;
  g_free(scene);

  printf("    %d rows from %.0f s of audio in %.1f s\n",
         n_seen, n_scene / (double)AUDIO_RATE, secs);
  dump();

  int want = n_slots * (msg_b ? 2 : 1);
  check(n_seen == want, "%d decodes published, %d transmitted", n_seen, want);
  dup_after_case = ft8_decoder_dup_count();
  printf("    %u repeats suppressed (the same transmission seen by a second window)\n",
         dup_after_case);
  check(reported == n_seen, "%d spots reported, one per decode", reported);
  check(count_text(msg_a) == n_slots,
        "'%s' reported %d times, sent %d", msg_a, count_text(msg_a), n_slots);
  if (msg_b)
    check(count_text(msg_b) == n_slots,
          "'%s' reported %d times, sent %d", msg_b, count_text(msg_b), n_slots);

  for (int k = 0; k < n_slots; k++) {
    char utc[8];
    slot_label(utc, first_slot + k, slot_len);
    const SEEN *a = find(msg_a, utc);
    double dt = dt0 + k * dt_step;
    check(a != NULL, "slot %s carries '%s' (sent %+.2f s into the slot)", utc, msg_a, dt);
    if (a == NULL) continue;
    check(fabsf(a->dt - (float)dt) < 0.25f,
          "slot %s dt %+.2f s (sent %+.2f)", utc, a->dt, dt);
    check(fabsf(a->freq - freq_a) < 6.0f,
          "slot %s freq %.1f Hz (sent %.0f)", utc, a->freq, freq_a);
    if (msg_b) {
      const SEEN *b = find(msg_b, utc);
      check(b != NULL, "slot %s carries '%s'", utc, msg_b);
      if (b) {
        // measure_snr() cuts a DFT per symbol at the decode's own timing, so it
        // reads the -24 dB floor for everything if that timing is out by as
        // little as one symbol -- which is exactly what it did.  Two stations
        // 12 dB apart pin both halves: a real measurement, and one that tracks
        // the level.  The spread is not asserted at 12 dB because the estimator
        // compresses as a signal gets strong (its own splatter inflates the
        // off-tone bins it calls noise), which is a known property of it.
        check(a->snr > -23.0f && b->snr > -23.0f,
              "slot %s SNRs measured (%.1f / %.1f dB), not the -24 dB floor",
              utc, a->snr, b->snr);
        check(a->snr - b->snr > 3.0f && a->snr - b->snr < 17.0f,
              "slot %s SNR spread %.1f dB tracks the 12 dB level difference",
              utc, a->snr - b->snr);
      }
    }
  }
  (void)wave_len;
  return 0;
}

static void run_noise_control(void) {
  printf("\nnegative control: band noise alone\n");
  const long n_scene = (long)(45.0 * AUDIO_RATE);
  float *scene = g_malloc0(sizeof(float) * n_scene);
  add_noise(scene, n_scene, 0.05f);
  reset_collect();
  ft8_decoder_set_protocol(0);
  ft8_decoder_set_enabled(FALSE);
  ft8_decoder_set_enabled(TRUE);
  feed(scene, n_scene);
  g_free(scene);
  dump();
  check(n_seen == 0, "%d decodes from 45 s of noise", n_seen);
}

// ---- the application's own transmitter -------------------------------------
// ft8_encoder.c, linked as it is in the app, its clock replaced and its
// scheduler ticked every 100 ms of audio the way its GLib timer ticks it.  What
// it emits goes through the decoder above, so this is the TX path checked
// against the RX path (the modulator further up is a separate construction;
// this one is the code that keys the radio).  The global RADIO and set_mox()
// are the two things the encoder reaches outside itself for.
RADIO *radio;
static gint64 tx_now_us = 0;
static gint64 tx_clock(void) { return tx_now_us; }
#define MAX_KEYS 16
static double key_up[MAX_KEYS], key_down[MAX_KEYS];
static int    n_up = 0, n_down = 0;
static double scene_t = 0.0;
void set_mox(RADIO *r, gboolean state) {
  if (r == NULL || r->mox == state) return;
  r->mox = state;
  if (state && n_up < MAX_KEYS)    key_up[n_up++] = scene_t;
  if (!state && n_down < MAX_KEYS) key_down[n_down++] = scene_t;
}

// One scripted action at a scene time.
// ACT_REPLACE_EVEN asks to replace an over in the OTHER parity than the odd
// one keyed: it must be refused, whatever the timing.
typedef enum { ACT_PREPARE, ACT_ARM_ODD, ACT_REPLACE, ACT_REPLACE_EVEN } ACT_KIND;
typedef struct {
  double      at;         // seconds from the scene's first sample
  ACT_KIND    kind;
  const char *text;
  gboolean    want;       // what prepare/replace must return
} TX_ACT;

static void run_tx_case(const char *name, int ft4, double scene_len,
                        const TX_ACT *acts, int n_acts,
                        const char *const *want_msg, const int *want_slot,
                        const double *want_dt, int n_want,
                        const char *const *never) {
  const double slot_len = ft4 ? 7.5 : 15.0;
  const long   n_scene = (long)(scene_len * AUDIO_RATE);
  const float  level = 0.12f;                 // the 0.9 peak brought to band level
  float *scene = g_malloc0(sizeof(float) * n_scene);

  printf("\n%s\n", name);
  radio->ft8_proto = ft4;
  radio->mox = FALSE;
  n_up = n_down = 0;
  ft8_tx_set_clock(tx_clock);
  ft8_tx_disarm();

  int next = 0;
  float max_step = 0.0f, prev = 0.0f;
  for (long k = 0; k < n_scene; k++) {
    scene_t = (double)k / AUDIO_RATE;
    tx_now_us = (gint64)((BASE_EPOCH + scene_t) * 1e6);
    while (next < n_acts && scene_t >= acts[next].at) {
      const TX_ACT *a = &acts[next++];
      if (a->kind == ACT_ARM_ODD) { ft8_tx_arm(FALSE); continue; }
      gboolean got = a->kind == ACT_PREPARE ? ft8_tx_prepare(a->text, 1200.0f)
                                            : ft8_tx_replace(a->text, 1200.0f,
                                                             a->kind == ACT_REPLACE_EVEN);
      check(got == a->want, "%5.2f s: %s '%s' %s", scene_t,
            a->kind == ACT_PREPARE ? "prepare" : "replace", a->text,
            got ? "accepted" : "refused");
    }
    if (k % (AUDIO_RATE / 10) == 0) ft8_tx_tick();
    float v = ft8_tx_next_sample();
    // A hard cut of a 0.9-peak tone steps by up to 0.9; a continuous-phase tone
    // at ~1.2 kHz moves at most 2*pi*1250/48000*0.9 ~ 0.15 per sample.
    if (fabsf(v - prev) > max_step) max_step = fabsf(v - prev);
    prev = v;
    scene[k] = v * level;
  }
  ft8_tx_disarm();
  ft8_tx_set_clock(NULL);

  for (int i = 0; i < n_up; i++)
    printf("    key up %6.2f s, down %6.2f s\n", key_up[i], i < n_down ? key_down[i] : -1.0);
  check(max_step < 0.2f, "largest sample step %.3f: no hard cut anywhere, a swap included",
        max_step);
  check(n_down == n_up, "every key-up has its key-down (%d / %d)", n_up, n_down);
  for (int i = 0; i < n_up && i < n_down; i++) {
    double slot_end = (floor(key_up[i] / slot_len) + 1.0) * slot_len;
    check(key_down[i] < slot_end, "over %d keyed down at %.2f s, inside its slot (ends %.1f)",
          i + 1, key_down[i], slot_end);
  }

  add_noise(scene, n_scene, 0.05f);
  reset_collect();
  ft8_decoder_set_protocol(ft4);
  ft8_decoder_set_enabled(FALSE);
  ft8_decoder_set_enabled(TRUE);
  feed(scene, n_scene);
  g_free(scene);
  dump();

  check(n_seen == n_want, "%d decodes, %d expected", n_seen, n_want);
  for (int i = 0; i < n_want; i++) {
    char utc[8];
    slot_label(utc, want_slot[i], slot_len);
    const SEEN *d = find(want_msg[i], utc);
    check(d != NULL, "slot %s carries '%s'", utc, want_msg[i]);
    if (d) {
      check(fabsf(d->dt - (float)want_dt[i]) < 0.25f, "slot %s dt %+.2f s (keyed %+.2f)",
            utc, d->dt, want_dt[i]);
      check(fabsf(d->freq - 1200.0f) < 6.0f, "slot %s freq %.1f Hz (sent 1200)", utc, d->freq);
    }
  }
  for (int i = 0; never && never[i]; i++)
    check(count_text(never[i]) == 0, "'%s' never decoded: it was replaced before it got out",
          never[i]);
}

static void run_tx_cases(void) {
  radio = g_new0(RADIO, 1);
  radio->can_transmit = TRUE;


  // FT8, odd slots.  A reply decided 0.9 s into our slot replaces the repeat
  // already on the air (the case that sent a third or more of all replies a
  // cycle late), and one decided 2.5 s in replaces it CUT; one decided 4.6 s in
  // waits.  A slot armed 0.8 s in starts late rather than a cycle later, one
  // armed 2.5 s in starts cut, one armed 4.5 s in does not start.  dt is what
  // the far end measures: keyed at t, the waveform's own start, less the
  // nominal 0.5 s — and for a cut start, the start it stands in for (2.0 s).
  static const TX_ACT ft8_acts[] = {
    {   5.0, ACT_PREPARE, "OH3AD TF1A HP94", TRUE  },
    {   5.0, ACT_ARM_ODD, NULL,              TRUE  },
    {  15.5, ACT_REPLACE_EVEN, "OH3AD TF1A RR73", FALSE }, // wrong parity: refused
    {  15.9, ACT_REPLACE, "OH3AD TF1A R-07", TRUE  },   // late reply: swapped in
    {  28.0, ACT_ARM_ODD, NULL,              TRUE  },   // repeat, keys at 45.0
    {  47.5, ACT_REPLACE, "OH3AD TF1A RR73", TRUE  },   // later still: swapped in cut
    {  63.0, ACT_PREPARE, "CQ TF1A HP94",    TRUE  },
    {  75.8, ACT_ARM_ODD, NULL,              TRUE  },   // late start
    {  79.6, ACT_REPLACE, "OH3AD TF1A 73",   FALSE },   // past the cut limit: refused
    { 107.5, ACT_ARM_ODD, NULL,              TRUE  },   // cut start
    { 139.5, ACT_ARM_ODD, NULL,              TRUE  },   // past the cut limit: waits
  };
  static const char *const ft8_msgs[] = { "OH3AD TF1A R-07", "OH3AD TF1A RR73",
                                          "CQ TF1A HP94", "CQ TF1A HP94" };
  static const int    ft8_slots[] = { 1, 3, 5, 7 };
  static const double ft8_dt[]    = { 0.9 + 0.01 - 0.5, 2.0 - 0.5, 0.8 - 0.5, 2.0 - 0.5 };
  static const char *const ft8_never[] = { "OH3AD TF1A HP94", "OH3AD TF1A 73", NULL };
  run_tx_case("FT8 transmitter: late reply swapped in, late and cut starts, refusals", 0, 150.0,
              ft8_acts, (int)G_N_ELEMENTS(ft8_acts), ft8_msgs, ft8_slots, ft8_dt,
              (int)G_N_ELEMENTS(ft8_msgs), ft8_never);
  check(n_up == 4, "keyed up %d times: slots 1, 3, 5 and 7, never slot 9 (armed 4.5 s in)", n_up);

  // FT4: 7.5 s slots, a 1 s late window, cut starts to 2 s.
  static const TX_ACT ft4_acts[] = {
    {  1.0, ACT_PREPARE, "OH3AD TF1A HP94", TRUE  },
    {  1.0, ACT_ARM_ODD, NULL,              TRUE  },
    {  8.1, ACT_REPLACE, "OH3AD TF1A R-07", TRUE  },
    { 13.0, ACT_ARM_ODD, NULL,              TRUE  },
    { 24.6, ACT_REPLACE, "OH3AD TF1A RR73", FALSE },   // 2.1 s in: refused
    { 39.0, ACT_ARM_ODD, NULL,              TRUE  },   // 1.5 s in: cut start
  };
  static const char *const ft4_msgs[] = { "OH3AD TF1A R-07", "OH3AD TF1A R-07",
                                          "OH3AD TF1A R-07" };
  static const int    ft4_slots[] = { 1, 3, 5 };
  static const double ft4_dt[]    = { 0.6 + 0.01 - 0.5, -0.5, 1.0 - 0.5 };
  static const char *const ft4_never[] = { "OH3AD TF1A HP94", "OH3AD TF1A RR73", NULL };
  run_tx_case("FT4 transmitter: late reply swapped in, cut start, refusal past 2 s", 1, 52.5,
              ft4_acts, (int)G_N_ELEMENTS(ft4_acts), ft4_msgs, ft4_slots, ft4_dt,
              (int)G_N_ELEMENTS(ft4_msgs), ft4_never);
  check(n_up == 3, "keyed up %d times: slots 1, 3 and 5", n_up);
}

// ---- WSJT-X UDP wire format ------------------------------------------------
// The logger side (RUMlogNG, JTAlert, Log4OM) is a QDataStream reader of
// NetworkMessage.hpp: one byte out of place and every field after it is read
// as something else, silently.  The heartbeat is pinned byte for byte against
// a datagram written out by hand from that header; the longer messages are read
// back field by field in its order, so a field added, dropped or reordered in
// wsjtx_wire.c is caught.
typedef struct { const uint8_t *p; int len, off, bad; } RD;
static uint32_t rd_u32(RD *r) {
  if (r->off + 4 > r->len) { r->bad = 1; return 0; }
  const uint8_t *b = r->p + r->off; r->off += 4;
  return ((uint32_t)b[0] << 24) | ((uint32_t)b[1] << 16) | ((uint32_t)b[2] << 8) | b[3];
}
static uint64_t rd_u64(RD *r) { uint64_t hi = rd_u32(r); return (hi << 32) | rd_u32(r); }
static unsigned rd_u8(RD *r) {
  if (r->off + 1 > r->len) { r->bad = 1; return 0; }
  return r->p[r->off++];
}
static void rd_str(RD *r, char *out, size_t cap) {
  uint32_t n = rd_u32(r);
  out[0] = '\0';
  if (r->bad || n > (uint32_t)(r->len - r->off) || n >= cap) { r->bad = 1; return; }
  memcpy(out, r->p + r->off, n); out[n] = '\0'; r->off += n;
}
static void rd_header(RD *r, uint32_t want_type) {
  char id[32];
  check(rd_u32(r) == WSJTX_MAGIC, "magic");
  check(rd_u32(r) == WSJTX_SCHEMA, "schema 2");
  uint32_t t = rd_u32(r);
  check(t == want_type, "message type %u (want %u)", t, want_type);
  rd_str(r, id, sizeof(id));
  check(strcmp(id, "MacHPSDR") == 0, "id \"%s\"", id);
}

static void run_wsjtx_wire(void) {
  printf("\n== WSJT-X UDP wire format ==\n");
  uint8_t buf[1024];
  char s[64];

  static const uint8_t hb_expect[] = {
    0xad,0xbc,0xcb,0xda, 0,0,0,2, 0,0,0,0,              // magic, schema 2, Heartbeat
    0,0,0,8, 'M','a','c','H','P','S','D','R',           // id
    0,0,0,3,                                            // max schema
    0,0,0,3, '4','.','7',                               // version
    0,0,0,0,                                            // revision ""
  };
  int n = wsjtx_heartbeat(buf, sizeof(buf), "MacHPSDR", "4.7", NULL);
  check(n == (int)sizeof(hb_expect) && memcmp(buf, hb_expect, sizeof(hb_expect)) == 0,
        "heartbeat is byte-exact (%d bytes)", n);
  check(wsjtx_heartbeat(buf, sizeof(hb_expect) - 1, "MacHPSDR", "4.7", NULL) == -1,
        "a buffer one byte short is refused, not overrun");

  // 2000-01-01 is JD 2451545 (the J2000 epoch's date); 1970-01-01 is 2440588.
  check(wsjtx_julian_day(946684800) == 2451545, "JD of 2000-01-01");
  check(wsjtx_julian_day(0) == 2440588 && wsjtx_julian_day(86399) == 2440588,
        "JD of 1970-01-01 holds the whole day");

  WSJTX_STATUS_INFO st = {
    .dial_hz = 14074000, .mode = "FT8", .dx_call = "OH3AD", .report = NULL,
    .tx_mode = "FT8", .tx_enabled = 1, .transmitting = 0, .decoding = 1,
    .rx_df = 1500, .tx_df = 1500, .de_call = "UW2N", .de_grid = "KN49",
    .dx_grid = "", .tx_message = "OH3AD UW2N KN49",
  };
  n = wsjtx_status(buf, sizeof(buf), "MacHPSDR", &st);
  RD r = { buf, n, 0, n < 0 };
  rd_header(&r, WSJTX_STATUS);
  check(rd_u64(&r) == 14074000ULL, "status dial frequency");
  rd_str(&r, s, sizeof(s)); check(strcmp(s, "FT8") == 0, "status mode \"%s\"", s);
  rd_str(&r, s, sizeof(s)); check(strcmp(s, "OH3AD") == 0, "status DX call \"%s\"", s);
  rd_str(&r, s, sizeof(s)); check(s[0] == '\0', "status NULL report written empty");
  rd_str(&r, s, sizeof(s)); check(strcmp(s, "FT8") == 0, "status Tx mode");
  unsigned txe = rd_u8(&r), txing = rd_u8(&r), dec = rd_u8(&r);
  check(txe == 1 && txing == 0 && dec == 1, "status Tx enabled / transmitting / decoding");
  uint32_t rxdf = rd_u32(&r), txdf = rd_u32(&r);
  check(rxdf == 1500 && txdf == 1500, "status Rx/Tx DF");
  rd_str(&r, s, sizeof(s)); check(strcmp(s, "UW2N") == 0, "status DE call");
  rd_str(&r, s, sizeof(s)); check(strcmp(s, "KN49") == 0, "status DE grid");
  rd_str(&r, s, sizeof(s));                          // DX grid
  rd_u8(&r); rd_str(&r, s, sizeof(s)); rd_u8(&r);    // watchdog, sub-mode, fast
  rd_u8(&r); rd_u32(&r); rd_u32(&r);                 // special op, tolerance, T/R
  rd_str(&r, s, sizeof(s)); check(strcmp(s, "Default") == 0, "status configuration name");
  rd_str(&r, s, sizeof(s)); check(strcmp(s, "OH3AD UW2N KN49") == 0, "status Tx message");
  check(!r.bad && r.off == n, "status read back to its last byte (%d of %d)", r.off, n);

  time_t on = 946684800 + 3600 + 61;   // 2000-01-01 01:01:01 UTC
  WSJTX_QSO_INFO q = {
    .time_on = on, .time_off = on + 60, .dx_call = "OH3AD", .dx_grid = "KP20",
    .tx_hz = 14075500, .mode = "FT8", .rst_sent = "-07", .rst_rcvd = "+02",
    .my_call = "UW2N", .my_grid = "KN49",
  };
  n = wsjtx_qso_logged(buf, sizeof(buf), "MacHPSDR", &q);
  r = (RD){ buf, n, 0, n < 0 };
  rd_header(&r, WSJTX_QSO_LOGGED);
  // Read each part into its own variable: a short-circuited && would skip the
  // rest of a failed QDateTime and desynchronise every field after it.
  uint64_t jd = rd_u64(&r); uint32_t ms = rd_u32(&r); unsigned spec = rd_u8(&r);
  check(jd == 2451545ULL && ms == 3721000U && spec == 1,
        "time off as QDateTime (JD %llu, %u ms of day, timespec %u)",
        (unsigned long long)jd, ms, spec);
  rd_str(&r, s, sizeof(s)); check(strcmp(s, "OH3AD") == 0, "QSO DX call");
  rd_str(&r, s, sizeof(s)); check(strcmp(s, "KP20") == 0, "QSO DX grid");
  check(rd_u64(&r) == 14075500ULL, "QSO Tx frequency");
  rd_str(&r, s, sizeof(s)); check(strcmp(s, "FT8") == 0, "QSO mode");
  rd_str(&r, s, sizeof(s)); check(strcmp(s, "-07") == 0, "QSO report sent");
  rd_str(&r, s, sizeof(s)); check(strcmp(s, "+02") == 0, "QSO report received");
  rd_str(&r, s, sizeof(s)); rd_str(&r, s, sizeof(s)); rd_str(&r, s, sizeof(s));   // power, comments, name
  jd = rd_u64(&r); ms = rd_u32(&r); spec = rd_u8(&r);
  check(jd == 2451545ULL && ms == 3661000U && spec == 1,
        "time on as QDateTime (JD %llu, %u ms of day, timespec %u)",
        (unsigned long long)jd, ms, spec);
  rd_str(&r, s, sizeof(s));                                                       // operator
  rd_str(&r, s, sizeof(s)); check(strcmp(s, "UW2N") == 0, "QSO my call");
  rd_str(&r, s, sizeof(s)); check(strcmp(s, "KN49") == 0, "QSO my grid");
  rd_str(&r, s, sizeof(s)); rd_str(&r, s, sizeof(s)); rd_str(&r, s, sizeof(s));   // exch x2, propagation
  check(!r.bad && r.off == n, "QSO logged read back to its last byte (%d of %d)", r.off, n);

  n = wsjtx_logged_adif(buf, sizeof(buf), "MacHPSDR", "<CALL:5>OH3AD <EOR>");
  r = (RD){ buf, n, 0, n < 0 };
  rd_header(&r, WSJTX_LOGGED_ADIF);
  rd_str(&r, s, sizeof(s)); check(strcmp(s, "<CALL:5>OH3AD <EOR>") == 0, "logged ADIF text");
  check(!r.bad && r.off == n, "logged ADIF read back to its last byte");

  n = wsjtx_close(buf, sizeof(buf), "MacHPSDR");
  r = (RD){ buf, n, 0, n < 0 };
  rd_header(&r, WSJTX_CLOSE);
  check(!r.bad && r.off == n, "close is the header alone");
}

int main(int argc, char **argv) {
  if (argc > 1 && strcmp(argv[1], "--selftest") != 0) {
    fprintf(stderr, "usage: %s --selftest\n", argv[0]);
    return 2;
  }
  ft8_decoder_init();
  ft8_decoder_set_clock(fake_clock);

  // Aligned FT8: two stations in every slot, 12 dB apart.  This is the case the
  // operator photographed -- every transmission decodable in two or three
  // consecutive windows.
  // The noise floor is set so the strong station lands near 0 dB and the weak
  // one 12 dB under it, i.e. both inside the range a real SNR estimate is
  // linear over -- far above it every signal reads the same compressed number
  // and the level check below would pass on an estimator that measured nothing.
  //
  // dt is 0.7 s and not something rounder because it has to put the scene in
  // the overlapping case ON PURPOSE.  An FT8 waveform is 12.64 s of a 15 s
  // window, so the windows that hold it whole span 2.36 s of a 2 s grid: with
  // the wrong phase exactly one window sees each transmission, the duplicate
  // never arises and a run passes while proving nothing.  0.7 s puts two
  // windows over the transmissions in two slots of the three — and the
  // suppressed-repeat count below is what says so, rather than this arithmetic.
  if (run_case("FT8, aligned to UTC, two stations per slot", 0, 3, 0.70, 0.0, 0.12f,
               "CQ TF1A HP94", 759.0f, 0.10f,
               "OH3AD UW2N KN49", 1503.0f, 0.025f)) return 1;
  check(dup_after_case > 0,
        "%u repeats were suppressed, so the overlap this guards was exercised",
        dup_after_case);

  // The same, 3 s late in the slot: a recording is not aligned to UTC, which is
  // the whole reason the windows overlap.  The slot label and dt must still be
  // the transmission's own, not the window's.
  if (run_case("FT8, transmissions 3 s late in their slot", 0, 2, 3.00, 0.0, 0.05f,
               "CQ TF1A HP94", 1200.0f, 0.10f, NULL, 0.0f, 0.0f)) return 1;

  // Walk the start position across a whole period of the 2 s decode grid.  The
  // band of positions a window can find a transmission at is finite (see
  // decode_hop in ft8_decoder.c), so a hop wider than it loses transmissions at
  // some phases and at no others — invisible to any fixed-dt test, and the fault
  // FT4's 1 s hop had against its 0.89 s band.
  if (run_case("FT8, start position swept across the decode grid", 0, 4, 0.0, 0.5, 0.05f,
               "CQ TF1A HP94", 900.0f, 0.10f, NULL, 0.0f, 0.0f)) return 1;

  if (run_case("FT4, start position swept across the decode grid", 1, 4, 0.0, 0.2, 0.05f,
               "CQ TF1A HP94", 1000.0f, 0.12f, NULL, 0.0f, 0.0f)) return 1;

  run_noise_control();
  run_tx_cases();
  run_wsjtx_wire();

  printf("\n%s\n", failures ? "ft8_offline: FAILED" : "ft8_offline: all checks passed");
  return failures ? 1 : 0;
}
