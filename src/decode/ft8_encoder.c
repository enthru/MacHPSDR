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
#include <string.h>
#include <time.h>
#include <stdint.h>
#include <stdbool.h>
#include <gtk/gtk.h>

#include <ft8/message.h>
#include <ft8/encode.h>
#include <ft8/constants.h>

// Prerequisite types for radio.h (mirrors the include order used elsewhere).
#include "discovered.h"
#include "adc.h"
#include "dac.h"
#include "receiver.h"
#include "transmitter.h"
#include "wideband.h"
#include "radio.h"       // RADIO, set_mox()
#include "main.h"        // global RADIO *radio
#include "ft8_encoder.h"

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

// ---- waveform constants ----------------------------------------------------
// FT8 and FT4 share this engine; the per-symbol sample count, symbol count and
// Gaussian BT differ by protocol (selected via radio->ft8_proto at prepare time).
#define FT8_TX_RATE     48000                 // mic / TX exchange rate (Hz)
#define FT8_TX_SPS      7680                  // FT8 samples per symbol (48000*0.16)
#define FT4_TX_SPS      2304                  // FT4 samples per symbol (48000*0.048)
#define FT8_TX_SAMPLES  (FT8_NN * FT8_TX_SPS) // longest waveform (606720, ~12.64 s)
#define GFSK_BT_FT8     2.0f                  // FT8 Gaussian filter bandwidth-time product
#define GFSK_BT_FT4     1.0f                  // FT4 Gaussian filter bandwidth-time product
#define GFSK_CONST_K    5.336446f             // pi * sqrt(2 / ln(2))
#define FT8_TX_AMPL     0.9f                  // waveform peak (leaves TX headroom)

// TRUE when FT4 is the selected protocol.  FT4_NN*FT4_TX_SPS (241920) < the FT8
// buffer size, so the shared wave[] buffer holds either waveform.
#define TX_IS_FT4()     (radio && radio->ft8_proto)

// Room for either protocol's symbols: FT4 has MORE (105) than FT8 (79).
#define FT8_TONES_MAX   (FT4_NN > FT8_NN ? FT4_NN : FT8_NN)
// UTC slot length in milliseconds (FT8 = 15 s, FT4 = 7.5 s).
#define TX_SLOT_MS()    (TX_IS_FT4() ? 7500L : 15000L)

// How late into its own slot a transmission may still start.  The reply to the
// other station is decided by a decode of THEIR slot, and that decode can land
// after OUR slot has begun: the decoder sees a transmission whole only in a
// window ending after it (windows hop every 2 s, not on UTC), so for a DX at
// dt 0 the answer is known anywhere from 13.1 to ~15.6 s into their slot, and
// for a late DX later still.  Starting only on the boundary put roughly a
// third to three quarters of all replies a whole cycle late (the repeat of the
// previous message went out instead).  A late start reads as a positive dt at
// the other end: FT8 starts nominally 0.5 s in, so 2 s is dt ≈ +1.5, inside
// what every decoder searches; FT4's window is narrower.
#define FT8_LATE_START_MS  2000
#define FT4_LATE_START_MS  1000
#define TX_LATE_START_MS() (TX_IS_FT4() ? FT4_LATE_START_MS : FT8_LATE_START_MS)

// Past that window a transmission may still begin, CUT: it starts at the point
// of the waveform a start at the end of the window would have reached by now,
// so it keys down where that one would (inside the slot) and the far end sees
// the same dt; what is lost is the head, which the decoder survives up to a
// point (two of FT8's three Costas arrays are still there).  A station is
// answered by a double-click on a decode that lands 13-16 s into ITS slot, so
// with the panel's refresh and a hand on the mouse the click is typically 1-4 s
// into ours: the 2 s window alone sent most answers a whole cycle late.
// The limits are measured in tools/ft8_offline.c, not guessed.
#define FT8_CUT_START_MS   4000
#define FT4_CUT_START_MS   2000
#define TX_CUT_START_MS()  (TX_IS_FT4() ? FT4_CUT_START_MS : FT8_CUT_START_MS)

// A replaced waveform is faded out over this many samples (10 ms) before the
// new one starts from its own ramp — cutting a full-amplitude tone dead is a
// key click.
#define FT8_TX_FADE        480

// ---- synthesized waveform (GTK thread writes, audio thread reads) ----------
// TWO buffers, so a transmission already on the air can be replaced by the
// message the QSO engine decided on a moment too late (see FT8_LATE_START_MS)
// without writing under the reader.  Rules:
//   - only the AUDIO thread changes `play`, and only under swap_mtx with a
//     request pending (`swap_req` = 1 + buffer);
//   - the GTK thread writes a buffer only while it is not `play` and no
//     request names it: it reads `play` and clears any pending request under
//     the lock, synthesises outside it, then posts the request under it.
// The audio thread only ever TRIES the lock, so it never waits on the GTK
// thread; a miss costs one sample of silence at the end of the fade.
static float            wave[2][FT8_TX_SAMPLES];
static int              wave_len[2] = { 0, 0 };
static volatile gint    play = 0;          // buffer being clocked out
static volatile gint    swap_req = 0;      // 0, or 1 + buffer to switch to
static GMutex           swap_mtx;
static int              fade_pos = 0;      // audio thread only
static volatile gint    swap_idx = 0;      // where the switched-to waveform starts (under swap_mtx)
// A cut start begins mid-waveform, at full amplitude: ramp it in over
// FT8_TX_FADE samples from this index (-1 = none).  Set by the GTK thread only
// while no transmission runs; cleared by the audio thread at a swap.
static volatile gint    ramp_from = -1;
static volatile gboolean have_wave = FALSE;

// ---- transmit / scheduler state --------------------------------------------
static volatile gint     tx_active = FALSE;   // clocking the waveform out now
static volatile gint     tx_idx = 0;          // next sample index (audio thread)
static gboolean          armed = FALSE;       // waiting for a slot boundary
static gboolean          arm_even = FALSE;    // desired slot parity
static long              last_started_slot = -1; // slot we last keyed up in
static gboolean          we_keyed = FALSE;    // did we raise MOX (so we drop it)
static guint             tick_id = 0;         // scheduler g_timeout id
static gint64            key_time_ms = 0;     // when WE last raised MOX (watchdog, ms)

// Wall clock; replaceable so tools/ft8_tx_offline.c can walk slots in no time.
static gint64 (*clock_fn)(void) = NULL;
static gint64 now_ms(void) {
  return (clock_fn ? clock_fn() : g_get_real_time()) / 1000;
}

// Hard safety cap on how long our keying may hold MOX.  Derived from the actual
// waveform length (FT8 ~12.64 s, FT4 ~5.04 s) plus a fixed margin: if the TX path
// never clocks the waveform out (e.g. MOX didn't actually engage, or a
// half-duplex/hardware stall), tx_idx never reaches wave_len and MOX would stick
// on forever.  This forces key-down regardless.
#define FT8_TX_MAX_MARGIN_MS  2000

// ===========================================================================
// Callsign hash table — ftx_message_encode() needs it to hash non-standard
// callsigns.  Same scheme as ft8_decoder.c / ft8_lib's demo decoder.
// ===========================================================================
#define CALLSIGN_HASHTABLE_SIZE 256

static struct {
  char     callsign[12];
  uint32_t hash;
} callsign_hashtable[CALLSIGN_HASHTABLE_SIZE];

// Both probe loops are BOUNDED, for the reason spelled out in ft8_decoder.c:
// scanning to the first empty slot spins for ever once the table is full.  The
// TX table fills far more slowly than the decoder's (only callsigns we pack go
// in, i.e. ours and whoever we work), but "slowly" is not "never" — an auto-QSO
// session that works 256 stations gets there — and a hang here is a transmitter
// that stops mid-sequence.  Full ⇒ the callsign is dropped, which at worst
// leaves a non-standard message unpackable.
static void hashtable_add(const char *callsign, uint32_t hash) {
  uint16_t hash10 = (hash >> 12) & 0x3FFu;
  int idx = (hash10 * 23) % CALLSIGN_HASHTABLE_SIZE;
  for (int probe = 0; probe < CALLSIGN_HASHTABLE_SIZE; probe++) {
    if (callsign_hashtable[idx].callsign[0] == '\0') {
      strncpy(callsign_hashtable[idx].callsign, callsign, 11);
      callsign_hashtable[idx].callsign[11] = '\0';
      callsign_hashtable[idx].hash = hash;
      return;
    }
    if (((callsign_hashtable[idx].hash & 0x3FFFFFu) == hash) &&
        (0 == strcmp(callsign_hashtable[idx].callsign, callsign))) {
      callsign_hashtable[idx].hash &= 0x3FFFFFu;
      return;
    }
    idx = (idx + 1) % CALLSIGN_HASHTABLE_SIZE;
  }
}

static bool hashtable_lookup(ftx_callsign_hash_type_t hash_type, uint32_t hash, char *callsign) {
  uint8_t shift = (hash_type == FTX_CALLSIGN_HASH_10_BITS) ? 12 :
                  (hash_type == FTX_CALLSIGN_HASH_12_BITS) ? 10 : 0;
  uint16_t hash10 = (hash >> (12 - shift)) & 0x3FFu;
  int idx = (hash10 * 23) % CALLSIGN_HASHTABLE_SIZE;
  for (int probe = 0; probe < CALLSIGN_HASHTABLE_SIZE; probe++) {
    if (callsign_hashtable[idx].callsign[0] == '\0') break;
    if (((callsign_hashtable[idx].hash & 0x3FFFFFu) >> shift) == hash) {
      strcpy(callsign, callsign_hashtable[idx].callsign); // c11[12] at the call site
      return true;
    }
    idx = (idx + 1) % CALLSIGN_HASHTABLE_SIZE;
  }
  callsign[0] = '\0';
  return false;
}

static ftx_callsign_hash_interface_t hash_if = {
  .lookup_hash = hashtable_lookup,
  .save_hash = hashtable_add
};

// ===========================================================================
// GFSK waveform synthesis (ported from ft8_lib's reference gen_ft8).
// ===========================================================================
static void gfsk_pulse(int n_spsym, float bt, float *pulse) {
  for (int i = 0; i < 3 * n_spsym; i++) {
    float t = i / (float)n_spsym - 1.5f;
    float a1 = GFSK_CONST_K * bt * (t + 0.5f);
    float a2 = GFSK_CONST_K * bt * (t - 0.5f);
    pulse[i] = (erff(a1) - erff(a2)) / 2.0f;
  }
}

static void synth_gfsk(float *out, int *out_len,
                       const uint8_t *sym, int n_sym, int nsps, float bt, float f0) {
  const int n_wave = n_sym * nsps;
  const float dphi_peak = 2.0f * (float)M_PI / nsps;   // hmod = 1

  float *dphi = g_malloc0(sizeof(float) * (n_wave + 2 * nsps));
  float *pulse = g_malloc(sizeof(float) * 3 * nsps);
  gfsk_pulse(nsps, bt, pulse);

  // Baseline carrier phase increment for the audio offset f0.
  for (int i = 0; i < n_wave + 2 * nsps; i++) {
    dphi[i] = 2.0f * (float)M_PI * f0 / FT8_TX_RATE;
  }
  // Overlay each symbol's smoothed frequency contribution.
  for (int i = 0; i < n_sym; i++) {
    int ib = i * nsps;
    for (int j = 0; j < 3 * nsps; j++) {
      dphi[j + ib] += dphi_peak * sym[i] * pulse[j];
    }
  }
  // Extend the first and last symbols to seed/settle the filter.
  for (int j = 0; j < 2 * nsps; j++) {
    dphi[j] += dphi_peak * pulse[nsps + j] * sym[0];
    dphi[j + n_sym * nsps] += dphi_peak * pulse[j] * sym[n_sym - 1];
  }

  float phi = 0.0f;
  for (int k = 0; k < n_wave; k++) {
    out[k] = FT8_TX_AMPL * sinf(phi);
    phi = fmodf(phi + dphi[k + nsps], 2.0f * (float)M_PI);
  }
  // Ramp the leading/trailing edges to suppress key clicks.
  int n_ramp = nsps / 8;
  for (int i = 0; i < n_ramp; i++) {
    float env = (1.0f - cosf(2.0f * (float)M_PI * i / (2 * n_ramp))) / 2.0f;
    out[i] *= env;
    out[n_wave - 1 - i] *= env;
  }

  *out_len = n_wave;
  g_free(dphi);
  g_free(pulse);
}

// ===========================================================================
// Slot scheduler (GTK main thread, ~100 ms tick).
// ===========================================================================
// The sample a transmission starting `in_slot` ms into its slot begins at: 0
// inside the late-start window, past it the head a start at the end of the
// window would already have sent (see FT8_CUT_START_MS).
static int start_index(long in_slot) {
  long late = TX_LATE_START_MS();
  if (in_slot <= late) return 0;
  return (int)((in_slot - late) * (FT8_TX_RATE / 1000));
}

static void clear_swap(void) {
  g_mutex_lock(&swap_mtx);
  swap_req = 0;
  g_mutex_unlock(&swap_mtx);
}

static gboolean tx_tick(gpointer data) {
  (void)data;
  if (!armed && !g_atomic_int_get(&tx_active)) { tick_id = 0; return G_SOURCE_REMOVE; }

  // Work in wall-clock milliseconds so FT4's 7.5 s slot boundaries (which fall on
  // half-seconds) are honoured; FT8's 15 s slots are a special case of the same.
  gint64 now = now_ms();
  long   slot_ms = TX_SLOT_MS();
  long   slot = (long)(now / slot_ms);
  long   in_slot = (long)(now % slot_ms);

  if (g_atomic_int_get(&tx_active)) {
    int len = wave_len[g_atomic_int_get(&play)];
    // Safety watchdog: never let our keying hold MOX past the waveform length +
    // margin, even if the TX path stops pulling samples (tx_idx would stall).
    gint64 max_ms = (gint64)len * 1000 / FT8_TX_RATE + FT8_TX_MAX_MARGIN_MS;
    if (we_keyed && key_time_ms && (now - key_time_ms) > max_ms) {
      log_error("ft8-tx: WATCHDOG — MOX held >%lldms (tx_idx=%d/%d), forcing key-down\n",
              (long long)max_ms, g_atomic_int_get(&tx_idx), len);
      g_atomic_int_set(&tx_active, FALSE);
      armed = FALSE;
      we_keyed = FALSE;
      set_mox(radio, FALSE);
      tick_id = 0;
      return G_SOURCE_REMOVE;
    }
    // Key down once the whole waveform has been clocked into the TX chain.
    if (g_atomic_int_get(&tx_idx) >= len && !g_atomic_int_get(&swap_req)) {
      g_atomic_int_set(&tx_active, FALSE);
      if (we_keyed) { we_keyed = FALSE; set_mox(radio, FALSE); }
      if (armed) return G_SOURCE_CONTINUE;   // next over already armed
      tick_id = 0;
      return G_SOURCE_REMOVE;
    }
    return G_SOURCE_CONTINUE;
  }

  // Armed and waiting: key up early in a matching-parity slot.  The late-start
  // window both absorbs GTK timer jitter and lets a reply decided just after
  // the boundary still go out in this slot (see FT8_LATE_START_MS); past it,
  // up to the cut-start limit, it goes out without its head.
  if (armed && have_wave && in_slot < TX_CUT_START_MS() && slot != last_started_slot &&
      ((slot % 2) == 0) == arm_even) {
    last_started_slot = slot;
    armed = FALSE;                      // consumed: an arm made during this over is the next one
    clear_swap();
    int idx = start_index(in_slot);
    if (idx > 0)
      log_info("ft8-tx: keying %ld ms into the slot, the first %.2f s of the message cut\n",
               in_slot, (double)idx / FT8_TX_RATE);
    g_atomic_int_set(&ramp_from, idx > 0 ? idx : -1);
    g_atomic_int_set(&tx_idx, idx);
    g_atomic_int_set(&tx_active, TRUE);
    log_debug_area(LOG_TX, "ft8-tx: slot boundary reached, keying up (in_slot=%ldms even=%d mox=%d)\n",
            in_slot, arm_even, radio->mox);
    key_time_ms = now;                  // arm the MOX safety watchdog
    if (!radio->mox) { we_keyed = TRUE; set_mox(radio, TRUE); }
  }
  return G_SOURCE_CONTINUE;
}

// ===========================================================================
// Public API
// ===========================================================================
// Encode `text` into tones; FALSE if it cannot be packed.
static gboolean encode_tones(const char *text, uint8_t *tones, int *n_sym) {
  ftx_message_t msg;
  ftx_message_init(&msg);
  if (ftx_message_encode(&msg, &hash_if, text) != FTX_MESSAGE_RC_OK) return FALSE;
  if (TX_IS_FT4()) { ft4_encode(msg.payload, tones); *n_sym = FT4_NN; }
  else             { ft8_encode(msg.payload, tones); *n_sym = FT8_NN; }
  return TRUE;
}

static void synth_into(int buf, const uint8_t *tones, int n_sym, float offset_hz) {
  if (TX_IS_FT4())
    synth_gfsk(wave[buf], &wave_len[buf], tones, n_sym, FT4_TX_SPS, GFSK_BT_FT4, offset_hz);
  else
    synth_gfsk(wave[buf], &wave_len[buf], tones, n_sym, FT8_TX_SPS, GFSK_BT_FT8, offset_hz);
}

gboolean ft8_tx_prepare(const char *text, float offset_hz) {
  // Never under a running transmission — that is ft8_tx_replace()'s job.
  if (g_atomic_int_get(&tx_active)) return FALSE;
  uint8_t tones[FT8_TONES_MAX];
  int n_sym = 0;
  if (!encode_tones(text, tones, &n_sym)) {
    have_wave = FALSE;
    return FALSE;
  }
  clear_swap();
  synth_into(g_atomic_int_get(&play), tones, n_sym, offset_hz);
  have_wave = TRUE;
  return TRUE;
}

gboolean ft8_tx_replace(const char *text, float offset_hz, gboolean tx_even) {
  if (!g_atomic_int_get(&tx_active)) return FALSE;
  // The over on the air must be in the parity the new message is meant for.
  // Answering a station re-picks the slot (opposite to the one it was heard
  // in), and a replace that ignored that put the reply on top of the very
  // station it was addressed to, for a whole wasted over.
  if (((last_started_slot % 2) == 0) != tx_even) return FALSE;
  gint64 now = now_ms();
  long slot_ms = TX_SLOT_MS();
  // Only inside the cut-start limit of the slot this transmission began in;
  // past it the new message waits for our next slot as before.
  long in_slot = (long)(now % slot_ms);
  if ((long)(now / slot_ms) != last_started_slot || in_slot >= TX_CUT_START_MS())
    return FALSE;
  uint8_t tones[FT8_TONES_MAX];
  int n_sym = 0;
  if (!encode_tones(text, tones, &n_sym)) return FALSE;

  g_mutex_lock(&swap_mtx);
  swap_req = 0;                       // a request not yet taken is superseded
  int spare = 1 - play;               // stable: nothing switches with no request
  g_mutex_unlock(&swap_mtx);

  synth_into(spare, tones, n_sym, offset_hz);

  // The switch happens after the fade-out, so the new waveform starts where a
  // transmission keyed THEN would (cut past the late-start window).
  int idx = start_index(in_slot + FT8_TX_FADE * 1000L / FT8_TX_RATE);
  g_mutex_lock(&swap_mtx);
  swap_idx = idx;
  swap_req = 1 + spare;
  g_mutex_unlock(&swap_mtx);
  have_wave = TRUE;
  key_time_ms = now;                  // the over now runs a full waveform from here
  log_debug_area(LOG_TX, "ft8-tx: message replaced %ldms into the slot (from sample %d)\n",
                 in_slot, idx);
  return TRUE;
}

void ft8_tx_arm(gboolean tx_even) {
  if (!have_wave) {                       // nothing valid to send (e.g. encode failed)
    log_error("ft8-tx: arm ignored — no valid waveform (encode failed?)\n");
    return;
  }
  log_debug_area(LOG_TX, "ft8-tx: armed for %s slots, waiting for boundary\n",
          tx_even ? "even" : "odd");
  arm_even = tx_even;
  armed = TRUE;
  if (tick_id == 0 && !clock_fn) {
    tick_id = g_timeout_add(100, tx_tick, NULL);
  }
}

void ft8_tx_disarm(void) {
  armed = FALSE;
  g_atomic_int_set(&tx_active, FALSE);
  clear_swap();
  if (we_keyed) { we_keyed = FALSE; set_mox(radio, FALSE); }
  // tx_tick removes itself on the next fire now that armed/tx_active are clear.
}

gboolean ft8_tx_active(void) {
  return g_atomic_int_get(&tx_active);
}

float ft8_tx_next_sample(void) {
  if (!g_atomic_int_get(&tx_active)) return 0.0f;
  int b = g_atomic_int_get(&play);
  int i = g_atomic_int_get(&tx_idx);

  if (g_atomic_int_get(&swap_req)) {
    // A replacement is waiting: fade the current waveform out first...
    if (fade_pos < FT8_TX_FADE) {
      float env = 1.0f - (float)(fade_pos + 1) / FT8_TX_FADE;
      fade_pos++;
      if (i >= wave_len[b]) return 0.0f;
      g_atomic_int_set(&tx_idx, i + 1);
      return wave[b][i] * env;
    }
    // ...then switch, without ever waiting on the GTK thread.
    if (!g_mutex_trylock(&swap_mtx)) return 0.0f;
    if (swap_req) {
      b = swap_req - 1;
      g_atomic_int_set(&tx_idx, swap_idx);
      g_atomic_int_set(&ramp_from, swap_idx > 0 ? swap_idx : -1);
      g_atomic_int_set(&play, b);
      swap_req = 0;
    }
    g_mutex_unlock(&swap_mtx);
    fade_pos = 0;
    i = g_atomic_int_get(&tx_idx);
  } else if (fade_pos) {
    fade_pos = 0;                         // a request withdrawn mid-fade
  }

  if (i >= wave_len[b]) return 0.0f;
  g_atomic_int_set(&tx_idx, i + 1);
  int r = g_atomic_int_get(&ramp_from);
  if (r >= 0 && i >= r && i < r + FT8_TX_FADE)
    return wave[b][i] * (float)(i - r + 1) / FT8_TX_FADE;
  return wave[b][i];
}

void ft8_tx_set_clock(gint64 (*fn)(void)) { clock_fn = fn; }
void ft8_tx_tick(void) { tx_tick(NULL); }
