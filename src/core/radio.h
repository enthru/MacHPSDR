/* Copyright (C)
* 2018 - John Melton, G0ORX/N6LYT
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

#ifndef RADIO_H
#define RADIO_H

#define MAX_RECEIVERS 8
#define MAX_DIVERSITY_MIXERS 2

#define MAX_BUFFER_SIZE 2048

#define TRANSMITTER_CHANNEL 8
#define WIDEBAND_CHANNEL 9

/* WDSP analyzer id for a receiver's BPSK LO-error helper: BASE + rx->channel,
 * so 24..31 for the eight receivers.
 *
 * It used to be one fixed id (10) for every receiver, which does not match the
 * object: a BPSK carries the band it is correcting, and each receiver has its
 * own. Two receivers with it enabled therefore aliased one analyzer -- both fed
 * Spectrum0 into it from different antennas, and closing either destroyed it
 * under the other. ASan caught exactly that, as a heap-use-after-free in
 * GetPixels off the surviving receiver's timer, on the first close.
 *
 * 24 keeps clear of the receivers (0..7), the transmitter (8), the wideband
 * window (9) and the sub-receiver WDSP channels (SUBRX_BASE_CHANNEL, 16..23);
 * the analyzer table is dMAX_DISPLAYS = 64 entries. */
#define BPSK_BASE_CHANNEL 24

#include "diversity_mixer.h"
#include "hl2.h"
#include "band.h"
#include "smeter_cal.h"

enum {
  ANAN_10=0,
  ANAN_10E,
  ANAN_100,
  ANAN_100D,
  ANAN_200D,
  ANAN_7000DLE,
  ANAN_8000DLE,
  ATLAS,
  HERMES,
  HERMES_2,
  ANGELIA,
  ORION_1,
  ORION_2,
  HERMES_LITE,
  HERMES_LITE_2
#ifdef SOAPYSDR
  ,SOAPY_DEVICE
#endif
};

enum {
  NONE=0,
  ALEX,
  APOLLO,
  N2ADR,
  HL2_MRF101
};

enum {
  KEYER_STRAIGHT=0,
  KEYER_MODE_A,
  KEYER_MODE_B
};


enum {
  REGION_OTHER=0,
  REGION_UK
};

#ifdef CWDAEMON
enum {
  CWGEN_RADIO = 0,
  CWGEN_PC
};
#endif

// Bottom-bar decoder selection for the digital modes (DIGU/DIGL). Single source
// of truth for which decoder, if any, taps the active receiver's demodulated
// audio. No decoder runs by default; the operator picks one from the Decode
// block. FT8/FT4 keep radio->ft8_proto in sync (0/1) for the TX/QSO/reporter
// path, which continues to read it. Persisted in radio_save_state.
typedef enum {
  DECODE_OFF = 0,   // no decoder (plain DIGU/DIGL listening)
  DECODE_FT8,       // FT8 decoder (ft8_proto = 0)
  DECODE_FT4,       // FT4 decoder (ft8_proto = 1)
  DECODE_SSTV,      // SSTV image decoder (Scottie/Martin)
  DECODE_WEFAX,     // WEFAX / HF radiofax image decoder
  DECODE_CW,        // CW (Morse) audio->text decoder
  DECODE_HFDL,      // HFDL (aviation HF data link) I/Q decoder (HFDL build flag)
  DECODE_APT,       // APT (NOAA weather satellite) image I/Q decoder (VHF FM)
  DECODE_ACARS,     // VHF ACARS (aviation VHF data link) I/Q decoder (HFDL build flag)
  DECODE_FREEDV2020,// FreeDV 2020 digital voice (codec2 + LPCNet build flag)
} decode_mode_t;

// Last entry of decode_mode_t — the decoder-selector rebuild walks up to it, so
// a new decoder added below without moving this would never be offered.
#define DECODE_LAST DECODE_FREEDV2020

typedef struct _radio {
  DISCOVERED *discovered;
  gboolean can_transmit;
  gint model;
  gint sample_rate;
  gint buffer_size;
  gint receivers;
  gint diversity_mixers;
  RECEIVER *receiver[MAX_RECEIVERS];
  TRANSMITTER *transmitter;
  HERMESLITE2 *hl2;
  RECEIVER *active_receiver;
  // FT8 (Phase 2): station identity + TX state. Persisted in radio_save_state.
  char station_call[16];   // operator callsign, used for FT8 TX/QSO
  char station_grid[8];    // 4/6-char Maidenhead locator
  gint ft8_proto;          // digital protocol: 0 = FT8 (15 s slot), 1 = FT4 (7.5 s slot)
  gint ft8_tx_offset;      // FT8 audio TX offset (Hz)
  gboolean ft8_tx_even;    // TX in even (TRUE) vs odd (FALSE) UTC slot
  gboolean ft8_erase_each; // FT8 panel: the decode list holds only the latest slot
  char ft8_cq_dir[8];      // directed-CQ modifier ("" = plain CQ; "DX"/"EU"/... or nnn)
  // FT8 decode-list colours, "#rrggbb" (defaults FT8_COL_*_DEFAULT in ft8_panel.h)
  char ft8_col_cq[8];       // CQ message text
  char ft8_col_new_dxcc[8]; // row background: DXCC entity never worked
  char ft8_col_new_band[8]; // row background: entity new on this band
  char ft8_col_hl_text[8];  // text on a highlighted (new DXCC / new band) row
  char ft8_col_hl_cq[8];    // CQ message text on a highlighted row
  GtkWidget *ft8_panel;    // embedded FT8 QSO panel (NULL unless open in DIGU)
  gboolean ft8_panel_open; // user toggled the big FT8 panel on (in place of RX2)
  gint decode_mode;        // decode_mode_t: which decoder taps DIGU/DIGL audio (OFF by default)
  GtkWidget *decode_sel;   // bottom-bar decoder selector combo (Off/FT8/FT4/SSTV)
  /* Plain-text mirror of the active bottom-bar decoder/RDS readout.  Updated on
     the GTK thread and consumed by the browser remote without touching widgets
     from a socket worker. */
  char decoder_status_title[32];
  char decoder_status_text[2048];
  GtkWidget *sstv_panel;   // embedded SSTV image panel (NULL unless open in DIGU/DIGL+SSTV)
  gboolean sstv_panel_open;// user toggled the SSTV image panel on (in place of RX2)
  GtkWidget *wefax_panel;  // embedded WEFAX image panel (NULL unless open in DIGU/DIGL+WEFAX)
  gboolean wefax_panel_open;// user toggled the WEFAX image panel on (in place of RX2)
  GtkWidget *cw_panel;     // embedded CW text panel (NULL unless open in CWL/CWU+CW)
  gboolean cw_panel_open;  // user toggled the CW text panel on (in place of RX2)
  GtkWidget *hfdl_panel;   // embedded HFDL message panel (NULL unless open in DIGU+HFDL)
  gboolean hfdl_panel_open;// user toggled the HFDL message panel on (in place of RX2)
  gboolean hfdl_log;       // append decoded HFDL messages to ~/.local/share/machpsdr/hfdl_log.txt
  gboolean hfdl_scan;      // decode every known HFDL channel in the passband, not just the dial
  GtkWidget *acars_panel;  // embedded VHF ACARS message panel (NULL unless open in AM+ACARS)
  gboolean acars_panel_open;// user toggled the ACARS message panel on (in place of RX2)
  gboolean acars_log;      // append decoded ACARS messages to ~/.local/share/machpsdr/acars_log.txt
  gboolean acars_scan;     // decode every known ACARS channel in the passband, not just the cursor
  gint wefax_lpm;          // WEFAX lines per minute (60/90/120/240; default 120)
  gint wefax_ioc;          // WEFAX Index Of Cooperation (576/288; default 576)
  gboolean wefax_autostart;// auto-detect the WEFAX start tone (default TRUE)
  gboolean wefax_autophase;// continuous auto-phasing / self-align (default TRUE)
  gboolean wefax_denoise;  // WEFAX impulse-noise despeckle (default TRUE)
  gboolean wefax_invert;   // WEFAX negative image / white<->black (default FALSE)
  gboolean wefax_autosave; // write each finished WEFAX page to disk before it is wiped
  char wefax_save_dir[512];// where (empty = ~/.local/share/machpsdr/wefax)
  gdouble wefax_contrast;  // manual exposure trim on the decoded page (1.0 = as decoded)
  gdouble wefax_brightness;// ...and its offset in grey levels (0 = as decoded)
  gboolean sstv_autosave;  // write each SSTV picture to disk before the next one wipes it
  char sstv_save_dir[512]; // where (empty = ~/.local/share/machpsdr/sstv)
  GtkWidget *apt_panel;    // embedded APT image panel (NULL unless open in FMN+APT)
  gboolean apt_panel_open; // user toggled the APT image panel on (in place of RX2)
  gint apt_channel;        // APT view: 0 = whole line, 1 = channel A, 2 = channel B
  gboolean apt_autosave;   // write each finished APT pass to disk before it is wiped
  char apt_save_dir[512];  // where to write them (empty = ~/.local/share/machpsdr/apt)
  gdouble apt_contrast;    // manual exposure trim on the decoded picture (1.0 = as decoded)
  gdouble apt_brightness;  // ...and its offset in grey levels (0 = as decoded)
  gboolean apt_map;        // draw the coastline/graticule map over the APT picture
  gdouble apt_time_trim;   // operator's time offset for the map, seconds (see apt_geo.h)
  char apt_tle_path[512];  // element sets for the georeferencing (empty = the default path)
  gint apt_rotate;         // APT picture orientation: 0 = as received, 1 = always 180°,
                           // 2 = north-up (180° on an ascending pass; needs element sets)
  gboolean ft8_log_udp;    // also send completed QSOs to a logger over the network
  char ft8_log_udp_host[64]; // UDP destination host/IP (WSJT-X-compatible logger)
  gint ft8_log_udp_port;   // UDP destination port (WSJT-X default 2237)
  gboolean ft8_pskr;       // report received FT8 spots to pskreporter.info
  // QO-100 (Es'hail-2) transponders (see qo100.c). Persisted.
  gint     qo100_transponder;  // QO100_TRANSPONDER_NB (narrow) or _WB (wideband/DATV)
  long long qo100_offset;      // downlink - uplink, Hz (0 => the standard 8089.5 MHz)
  gboolean qo100_bandplan;     // draw the transponder band plan over the spectrum
  gint     band_plan_region;   // which region the panadapter band-plan overlay uses
                               // (band_plan_region_t: 0=US/R2, 1=R1, 2=R3)
  gboolean qo100_beacon_lock;  // continuously trim the LNB's LO error against a beacon
  gint     qo100_beacon_sel;   // which beacon: QO100_BEACON_SEL_* (persisted, so
                               // the middle one is appended at 3, not inserted)
  long long qo100_lnb_lo;      // receive converter (LNB) local oscillator, Hz
  long long qo100_tx_lo;       // uplink converter local oscillator, Hz (0 = none)
  gboolean qo100_beacon_ref;   // draw a level reference line at the beacon's strength
  gint     qo100_correct_ds;   // how often the lock may trim the LO, in TENTHS of a
                               // second (QO100_CORRECT_DS_MIN..MAX). It is the
                               // operator's number, not the loop's: the cadence
                               // used to be derived from the error and the drift
                               // and there was no way to overrule it.
  gboolean qo100_digital_trim; // fine corrections go into the receiver's digital
                               // shift (rx->lo_trim) and the LO moves only when
                               // they have added up. Off by default, and with it
                               // off the loop never trims a shift.
  // DX cluster client (P4.2): telnet spot feed + panadapter overlay. Persisted.
  gboolean cluster_enable;      // connect to DX cluster
  gboolean cluster_spots_show;  // draw spot overlay on panadapter
  char     cluster_host[64];
  gint     cluster_port;
  char     cluster_login[16];   // login call (empty => use station_call)
  gint     cluster_spots_font;  // spot-label font size in px (overlay)
  gint     cluster_spots_on;    // where to draw: 0=panadapter, 1=waterfall, 2=both
  // spot-label background colour (drawn behind each callsign so it stays
  // readable over the trace); RGBA as 4 doubles to keep GdkRGBA out of radio.h
  double   cluster_spots_bg_r, cluster_spots_bg_g, cluster_spots_bg_b, cluster_spots_bg_a;
  gboolean cluster_spots_fg_dxcc; // TRUE: colour label+tick by DXCC entity; FALSE: use the fixed fg below
  double   cluster_spots_fg_r, cluster_spots_fg_g, cluster_spots_fg_b, cluster_spots_fg_a; // fixed label colour
  // TCI (Expert Electronics) control server over WebSocket (see tci.c). Phase A
  // = control only (VFO/mode/PTT). Persisted in radio_save_state.
  gboolean tci_enable;          // run the TCI server
  gint     tci_port;            // listen port (default TCI_DEFAULT_PORT 40001)
  // Embedded browser remote.  The listener is LAN-wide when enabled; optional
  // HTTP Basic authentication stores only a salted password hash.
  gboolean web_enable;
  gboolean web_tx_enable;      // session-only browser PTT arm; never persisted
  gint     web_port;
  gboolean web_auth_enable;
  char     web_auth_user[65];
  char     web_auth_salt[37];
  char     web_auth_hash[65];
  // Optional second, view-only login (same salted-hash storage).  It is in
  // force only while password protection is on and both fields are set.
  char     web_view_user[65];
  char     web_view_salt[37];
  char     web_view_hash[65];
  char     web_tls_bundle[512];
  gint     web_rtc_port;
  // I/Q + audio recorder (see recorder.c). Persisted in radio_save_state.
  char rec_dir[512];       // output directory ("" = default ~/.local/share/machpsdr)
  gboolean rec_iq;         // write the off-air I/Q WAV
  gboolean rec_af;         // write the demodulated-audio WAV
  DIVMIXER *divmixer[MAX_DIVERSITY_MIXERS+1];
  gint alex_rx_antenna;
  gint alex_tx_antenna;
  // S-meter offset in dB, per HF segment and per transverter slot
  // (smeter_cal.h); radio_smeter_calibration() picks a receiver's.
  SMETER_CAL smeter_cal;
  gdouble panadapter_calibration;
  gdouble swr_alarm_value;
  // What an SWR above swr_alarm_value DOES (SWR_PROTECT_*), and whether a Tune
  // carrier is exempt (an ATU tunes exactly while the SWR is high).
  gint swr_protect;
  gboolean swr_protect_ignore_tune;
  gboolean swr_tripped;    // BLOCK fired: drive is zero and keying refused until reset
  gboolean swr_reduced;    // REDUCE fired: drive cut for the rest of this over
  gint temperature_alarm_value;
  double ppm_correction_value;  // oscillator error, parts-per-million (fractional)
  int ppm_ref_station;     // index into the ppm_cal.c reference-station table

  gint cw_keyer_sidetone_frequency;
  gint cw_keyer_sidetone_volume;
  gboolean cw_keys_reversed;
  gint cw_keyer_speed;
  gint cw_keyer_mode;
  gint cw_keyer_weight;
  gint cw_keyer_spacing;
  gint cw_keyer_internal;
  gint cw_keyer_ptt_delay;
  gint cw_keyer_hang_time;
  gboolean cw_breakin;
  gboolean cwdaemon;

  // CW message memories (Phase 4.4a): free-text buttons + free-text sender in
  // cw_panel.c, expanded via cw_encoder.c's cw_expand_macros() (%C -> station
  // callsign) before transmission. Editable in Configure -> CW.
  #define CW_N_MEMORIES 8
  #define CW_MSG_LEN    64
  char cw_memory[CW_N_MEMORIES][CW_MSG_LEN];
  
  gdouble protocol1_timer;
  gdouble hang_time_ctr;
  
  #ifdef CWDAEMON
  gboolean cw_generation_mode;
  
  gint cwdaemon_running;
  gint cwd_port;
  gboolean cwd_sidetone;

  struct sockaddr_in request_addr;
  socklen_t request_addrlen;

  struct sockaddr_in reply_addr;
  socklen_t reply_addrlen;
  int socket_descriptor;  
  #endif


  gboolean local_microphone;
  gchar *microphone_name;

  struct SoundIoDevice *input_device;
  struct SoundIoInStream *input_stream;
  struct SoundIoRingBuffer *ring_buffer;
  gboolean input_started;
  // Mic counterpart of RECEIVER.output_stream_error: set from libsoundio's
  // error_callback thread when the capture device dies, gates a single recovery
  // idle.  See output_stream_error.
  gint input_stream_error;
  GMutex ring_buffer_mutex;
  GCond ring_buffer_cond;
  // device-rate -> 48 kHz resampler state for the local microphone input, used
  // when the capture device does not run at 48 kHz (e.g. a Bluetooth headset
  // mic at 16 kHz). mic_resample_rate==0 means "native 48 kHz, no resampling".
  gint    mic_resample_rate;
  gdouble mic_resample_phase;
  gfloat  mic_resample_prev;
  
  GMutex delete_rx_mutex;  
  
#if !defined(__APPLE__) && !defined(_WIN32)   // Linux: ALSA + PulseAudio
  pa_simple* microphone_stream;
  snd_pcm_t *record_handle;
#endif

  gint local_microphone_buffer_size;
  gint local_microphone_buffer_offset;
  float *local_microphone_buffer;
  GMutex local_microphone_mutex;

  gboolean mic_boost;
  gboolean mic_ptt_enabled;
  gboolean mic_bias_enabled;
  gboolean mic_ptt_tip_bias_ring;

  gboolean mic_linein;
  gint linein_gain;

  gboolean mox;
  gboolean tune;
  gboolean vox;
  gboolean ptt;
  gboolean dot;
  gboolean dash;
  gboolean local_ptt;

  gboolean adc_overload;
  gboolean IO1;
  gboolean IO2;
  gboolean IO3;
  gint AIN3;
  gint AIN4;
  gint AIN6;

  gboolean pll_locked;
  gint supply_volts;

  gint mercury_software_version;
  gint penelope_software_version;
  gint ozy_software_version;

  gboolean atlas_mic_source;
  gint atlas_clock_source_10mhz;
  gboolean atlas_clock_source_128mhz;

  gboolean classE;

  guchar oc_tune;

  gint OCfull_tune_time;
  gint OCmemory_tune_time;
  long long tune_timeout;

  gint filter_board;

  gboolean display_filled;

  GtkWidget *visual;
  GtkWidget *rx_container;
  gboolean rx_paned_restore;
  GtkWidget *bottom_bar;
  GtkWidget *mox_button;
  GtkWidget *vox_button;
  GtkWidget *tune_button;
  GtkWidget *mic_level;
  cairo_surface_t *mic_level_surface;
  GtkWidget *mic_gain;
  GtkWidget *drive_level;

  GtkWidget *preamp_button;
  GtkWidget *att10_button;
  GtkWidget *att20_button;
  GtkWidget *preamp_check;  // ADC-0 "Preamp" check button on the Radio config page
  GtkWidget *att10_check;   // ADC-0 "Att10" check button on the Radio config page
  GtkWidget *att20_check;   // ADC-0 "Att20" check button on the Radio config page
  char preamp_label[32];
  char att10_label[32];
  char att20_label[32];

  int theme;   // main-window skin index (see css.c); 0 = Charcoal (default)
  // Font families for the whole UI, ONE name each (not a fallback list — see
  // css.h). Empty means "use the platform default", which is what a fresh
  // config and a cleared picker both give.
  char ui_font[64];
  char ui_font_mono[64];

  // Scroll-wheel tuning direction, independently per surface (see vfo.c /
  // receiver_scroll_cb). FALSE keeps the default "scroll up tunes up"; TRUE
  // reverses it for operators used to the opposite convention.
  gboolean vfo_scroll_reversed;  // the VFO digit readouts
  gboolean pan_scroll_reversed;  // the panadapter / waterfall

  GtkWidget *dialog;
  
  GtkWidget *txmeter_info;
  cairo_surface_t *meter_surface;

  GtkWidget *oc_rx_b[BANDS * 8];
  GtkWidget *oc_tx_b[BANDS * 8];  
  gulong *oc_tx_signal_id;
  gulong *oc_rx_signal_id;
  
  ADC adc[2];
  DAC dac[2];

  WIDEBAND *wideband;

  gboolean vox_enabled;
  double vox_threshold;
  double vox_hang;
  double vox_peak;
  guint vox_timeout;

  int region;

  // Changed by the GTK thread while the Soapy/fake RX and TX worker threads
  // read it.  Access through radio_iqswap_{get,set}(): a plain gboolean here
  // made the live "Swap I & Q" control a data race, so an optimised worker was
  // allowed to keep using the value it saw when it started.
  gint iqswap;

  // Remove the zero-IF DC spike in software on a SoapySDR device (HackRF,
  // PlutoSDR, RTL): see src/dsp/dc_block.h for why neither driver can do it.
  // Read by the SoapySDR DSP worker and written by the GTK thread while it
  // runs, so it takes the same atomic accessors iqswap does. Persisted; on by
  // default for a SoapySDR device and meaningless (and unread) for any other.
  gint dc_block;

  // I/Q Player (fake device): path of the WAV recording to loop, chosen in
  // Configure -> Radio. Empty => synthetic noise+tones. Persisted.
  char iq_player_file[512];
  // Carrier de-rotation applied to that recording, Hz (Configure -> Radio).
  // A capture whose signal of interest is not at DC — e.g. an HFDL burst
  // sitting ~15 kHz off the LO the SDR was tuned to — cannot be demodulated
  // without this. Persisted; MACHPSDR_FAKE_OFFSET overrides it at start-up.
  gdouble iq_player_offset;

  gint which_audio;
  gint which_audio_backend;

  gboolean midi_enabled;
  char midi_filename[512];   // path under an unbounded home dir; see radio_state.c
  
  gboolean qos_flag;

  GtkWidget *rds_label[3];   // bottom-bar decoder readout (3-line RDS in WFM)
  GtkWidget *rds_title;      // bottom-bar decoder module title ("RDS" in WFM, else "Decode")
  GtkWidget *ft8_label;      // bottom-bar FT8 readout (up to 6 decode lines in DIGU)
  GtkWidget *ft8_expand_btn; // bottom-bar toggle: open/close the big FT8 panel (DIGU only)
  GtkWidget *sstv_expand_btn;// bottom-bar toggle: open/close the SSTV image panel (DIGU/DIGL)
  GtkWidget *wefax_expand_btn;// bottom-bar toggle: open/close the WEFAX image panel (DIGU/DIGL)
  GtkWidget *cw_expand_btn;  // bottom-bar toggle: open/close the CW text panel (CWL/CWU)
  GtkWidget *hfdl_expand_btn;// bottom-bar toggle: open/close the HFDL message panel (DIGU)
  GtkWidget *apt_expand_btn; // bottom-bar toggle: open/close the APT image panel (FMN)
  GtkWidget *acars_expand_btn;// bottom-bar toggle: open/close the ACARS message panel (AM)

  // The ADC rate the operator has chosen for a SoapySDR device whose
  // radio->sample_rate is a real hardware rate; 0 = whatever the per-model
  // table in create_radio picks. Restored before building the streams at start;
  // live changes rebuild RX streams and TX DSP together while not transmitting.
  int soapy_adc_rate;
  // What the per-model table in create_radio picked, kept because the choice
  // above overwrites sample_rate: without it "put it back the way it was" is
  // not expressible, and a drop-down cannot say which row is the default.
  int soapy_adc_rate_default;
  // Which physical TX output (0 = TX1, 1 = TX2) the SoapySDR transmitter drives,
  // where the driver offers more than one (info.soapy.tx_outputs).
  int soapy_tx_output;

  int wfm_deemphasis;        // broadcast-FM de-emphasis: 0 = 50 us, 1 = 75 us
  int rds_rbds;              // RDS PTY names: 0 = RDS (Europe), 1 = RBDS (N. America)

} RADIO;

static inline gboolean radio_iqswap_get(const RADIO *r) {
  return g_atomic_int_get(&r->iqswap) != 0;
}

static inline void radio_iqswap_set(RADIO *r,gboolean enabled) {
  g_atomic_int_set(&r->iqswap,enabled ? TRUE : FALSE);
}

static inline gboolean radio_dc_block_get(const RADIO *r) {
  return g_atomic_int_get(&r->dc_block) != 0;
}

static inline void radio_dc_block_set(RADIO *r,gboolean enabled) {
  g_atomic_int_set(&r->dc_block,enabled ? TRUE : FALSE);
}

/* --headless: the radio runs with no window on screen, as a server for the
   browser remote only.  The GTK widget tree is still built (the application is
   written around it) but never shown, so nothing is rendered; the analyzer gets
   a fixed width instead of one from a widget allocation that never arrives.
   radio_headless_web_tx is --web-tx, the launch-time stand-in for the
   desktop's session-only browser-PTT arm.  Both defined in main.c. */
extern gboolean radio_headless;
extern gboolean radio_headless_web_tx;

extern int radio_restart(void *data);
extern int radio_start(void *data);
extern gboolean isTransmitting(RADIO *r);
extern RADIO *create_radio(DISCOVERED *d);
extern void delete_receiver(RECEIVER *rx);
#ifdef SOAPYSDR
// The receiver that owns the hardware RX channel -- see the definition. Never
// radio->receiver[0]: that slot can be empty, and its receiver need not be the
// one the device is tuned to.
extern RECEIVER *radio_soapy_hw_receiver(struct _radio *r);
#endif
extern void delete_diversity_mixer(DIVMIXER *dmix);
extern void frequency_changed(RECEIVER *rx);
// PPM oscillator-error correction (Hz) to add to an RF tune frequency f_rf
// (dial minus LO offset, Hz). Scales the configured ppm by f_rf in whole MHz,
// matching the long-standing Protocol-1 formula.
extern long long radio_ppm_correction(long long f_rf);
// The S-meter offset (dB) for where this receiver is listening: its
// transverter's when it is on one, else the HF segment of the RF at the radio.
extern double radio_smeter_calibration(RECEIVER *rx);
// What an uncalibrated S-meter offset is on this device (a new transverter).
extern double radio_smeter_cal_default(void);
extern void radio_set_wfm_deemphasis(RADIO *radio, int sel);
extern int add_receiver(void *data, gboolean show_rx);
extern int add_diversity_mixer(void *data, RECEIVER *rx_visual, RECEIVER *rx_hidden); // TODO - does this *need* a prototype?
extern void add_receivers(RADIO *r);
extern void radio_rebuild_rx_stack(RADIO *r);
/* Detach a widget from whichever container type holds it (paned/box/other),
   dropping that container's reference. */
extern void child_remove_from_parent(GtkWidget *child);
extern void add_transmitter(RADIO *r);
extern void radio_save_state(RADIO *radio);
// Repaint the bottom-bar Record button from recorder_active(). GTK thread only.
extern void radio_record_button_sync(void);

enum { SWR_PROTECT_INDICATE=0, SWR_PROTECT_REDUCE, SWR_PROTECT_BLOCK, SWR_PROTECT_MODES };
#define SWR_TRIP_HOLD_US   300000   // SWR must stay over the alarm this long to act
#define SWR_REDUCE_FACTOR  0.25     // REDUCE: power scale (-6 dB)
extern void radio_swr_protect_check(RADIO *r);
extern void radio_swr_reset(RADIO *r);
extern double radio_swr_drive_scale(RADIO *r);
extern void radio_restore_state(RADIO *radio);
extern void radio_refresh_skin(RADIO *radio);
extern void delete_wideband(WIDEBAND *w);
extern void vox_changed(RADIO *r);
extern void ptt_changed(RADIO *r);
/* GTK4: pointer input via a GtkGestureClick (see radio.c). */
extern void set_mox(RADIO *r,gboolean state);
#ifdef FT8
extern void radio_ft8_panel_sync(RADIO *r);
extern void radio_sstv_panel_sync(RADIO *r);
extern void radio_wefax_panel_sync(RADIO *r);
extern void radio_cw_panel_sync(RADIO *r);
extern void radio_hfdl_panel_sync(RADIO *r);
extern void radio_acars_panel_sync(RADIO *r);
extern void radio_apt_panel_sync(RADIO *r);
// Push the persisted APT settings (view, exposure, auto-save) into the decoder.
// Called at start-up as well as from the panel, because auto-saving a pass has
// to work with the panel closed — that is the case it exists for.
extern void radio_apt_settings_sync(RADIO *r);
extern void radio_apt_geo_pump(RADIO *r);
// The same for every image decoder (APT + SSTV + WEFAX auto-save and exposure).
extern void radio_image_settings_sync(RADIO *r);
#endif
extern void set_tune(RADIO *r,gboolean state);
/* Signed offset of the Tune carrier from the transmit dial: the emission is
   `dial + this`. One spelling, so a predictor cannot drift from the emitter --
   see the comment on the definition. */
extern double radio_tune_tone_hz(RADIO *r);
/* Program the PostGen block for the currently selected Tune signal (single tone
   or two-tone) without keying it -- shared by set_tune and the live spacing
   control. */
extern void radio_tune_program_signal(RADIO *r);
extern void radio_change_region(RADIO *r);
extern void radio_change_audio(RADIO *r,int selected);
extern void radio_change_audio_backend(RADIO *r,int selected);
extern void update_radio(RADIO *radio);
#ifdef CWDAEMON
extern void radio_change_cwgeneration(RADIO *r);
#endif

/* Included last: every source including radio.h has already included GTK, so
 * the UI-call aliases cannot affect GTK's own function declarations. */
#include "i18n.h"
#endif
