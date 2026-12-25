/* Copyright (C)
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

#include <gtk/gtk.h>
#include <math.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "receiver.h"
#include "transmitter.h"
#include "wideband.h"
#include "discovered.h"
#include "adc.h"
#include "dac.h"
#include "radio.h"
#include "mode.h"
#include "log.h"
#include "ppm_cal.h"

// Reference stations, ordered most-useful-first for a shortwave SDR.  The HF
// carrier standards (RWM/WWV/CHU/BPM) all radiate a strong continuous carrier
// that is disciplined to a national frequency standard, so a measured offset
// is pure receiver-oscillator error.  The LF/MF entries are only reachable by
// front-ends that tune that low.
static const PPM_STATION stations[] = {
  { "RWM 4.996 MHz (Russia)",   4996000LL },
  { "RWM 9.996 MHz (Russia)",   9996000LL },
  { "RWM 14.996 MHz (Russia)", 14996000LL },
  { "WWV 2.5 MHz (USA)",        2500000LL },
  { "WWV 5 MHz (USA)",          5000000LL },
  { "WWV 10 MHz (USA)",        10000000LL },
  { "WWV 15 MHz (USA)",        15000000LL },
  { "WWV 20 MHz (USA)",        20000000LL },
  { "CHU 3.330 MHz (Canada)",   3330000LL },
  { "CHU 7.850 MHz (Canada)",   7850000LL },
  { "CHU 14.670 MHz (Canada)", 14670000LL },
  { "BPM 5 MHz (China)",        5000000LL },
  { "BPM 10 MHz (China)",      10000000LL },
  { "BPM 15 MHz (China)",      15000000LL },
  { "MSF 60 kHz (UK)",            60000LL },
  { "DCF77 77.5 kHz (Germany)",   77500LL },
  { "Droitwich 198 kHz (UK)",    198000LL },
};

int ppm_station_count(void) {
  return (int)(sizeof(stations)/sizeof(stations[0]));
}

const PPM_STATION *ppm_station(int index) {
  if(index<0 || index>=ppm_station_count()) return NULL;
  return &stations[index];
}

void ppm_cal_tune_to_station(RADIO *r, int index) {
  const PPM_STATION *st=ppm_station(index);
  if(st==NULL) return;
  RECEIVER *rx=r->active_receiver;
  if(rx==NULL) return;

  r->ppm_ref_station=index;

  // Park the exact carrier at the VFO centre and go CW-USB so it beats down to
  // a clean tone at the sidetone offset (mirrors the bookmark-recall retune
  // path in bookmark_dialog.c).
  rx->frequency_a=st->freq;
  rx->ctun=0;
  rx->ctun_frequency=st->freq;
  receiver_mode_changed(rx,CWU);
  frequency_changed(rx);
}

// ---------------- Automatic carrier-offset measurement ----------------
//
// The measurement works on the raw off-air I/Q (independent of the demod mode),
// so it is unaffected by CW/SSB shift conventions.  The active RX is retuned so
// the reference carrier lands at a fixed baseband offset (PPM_MEAS_OFFSET) —
// well clear of the DC-offset spike at 0 Hz.  The stream is decimated to about
// PPM_DEC_RATE by a CIC, so the resolution and the length of a run are the same
// at a 192 kHz span and a 9.6 MHz one (undecimated, a 32768-point frame at
// 9.6 MHz is 3.4 ms and a 293 Hz bin).  A windowed FFT locates the carrier bin,
// parabolic interpolation refines it to a fraction of a bin, and the frames
// that agree are averaged to beat down ionospheric Doppler jitter.
//
// A CARRIER IS ONLY BELIEVED WHERE IT CAN BE, AND ONLY IF THE FRAMES AGREE.
// This used to take the strongest bin of the whole span against a "peak/mean ≥
// 10" gate — and the largest of 32768 bins of pure noise is ln(32768) ≈ 10.4
// times the mean, so noise passed every frame, the "carrier" was a random bin
// up to fs/2 away, and the clamp wrote −500/+500 ppm.  Now:
//   - the peak is searched only in the window a ppm value inside ±PPM_LIMIT can
//     put the carrier in (±5 kHz at 10 MHz, ±30 Hz at 60 kHz);
//   - it must stand PPM_MIN_SNR above the MEDIAN of the bins around it (the
//     median is not dragged up by the carrier itself);
//   - PPM_MIN_AGREE frames must find it AND land within PPM_AGREE_HZ of their
//     median — noise, a fading voice, a wandering birdie: none agree.
// Anything short of that writes nothing.
//
// Closed-loop correction, derived from the mixing model (commanded frequency C
// is produced by the hardware at C·(1+e), e = fractional clock error):
//   measured carrier baseband  = PPM_MEAS_OFFSET − B·(p/1e6 + e),   B = carrier−lo
//   residual                   = measured − PPM_MEAS_OFFSET = −B·(p/1e6 + e)
//   for zero error we need p/1e6 = −e, i.e.
//   p_new = p_old + (residual / B)·1e6
// A positive residual (carrier sits above the intended offset) therefore raises
// the ppm value.  The sign depends on the I/Q order, and the receiver's buffer
// is (Q, I): WDSP reads it that way (analyzer.c Spectrum0: I from pbuff[2k+1],
// Q from pbuff[2k]), so that is the sense the panadapter — and therefore
// "the carrier sits above the LO" — is in.  Reading it as (I, Q) here would
// mirror the baseband, putting the carrier at −PPM_MEAS_OFFSET where the search
// window is not looking and inverting the residual, i.e. driving the loop the
// wrong way.  tools/ppm_offline.c pins the sign.

#define PPM_FFT_N        32768   // FFT size (power of two), at the decimated rate
#define PPM_DEC_RATE     48000   // target rate after the CIC (Hz)
#define PPM_CIC_ORDER    5       // ~-100 dB alias rejection 5 kHz either side of a null
#define PPM_CIC_SCALE    1048576.0  // 2^20: input to integer for the CIC
#define PPM_CIC_CLAMP    4.0     // |input| bound, so D^5 * 2^22 fits in 63 bits
#define PPM_MEAS_OFFSET   1500.0 // Hz the carrier is parked at, away from DC
#define PPM_FRAMES        6      // frames analysed for the result
#define PPM_MIN_AGREE     4      // ...of which this many must find the same line
#define PPM_SETTLE        1      // frames discarded after retune (PLL/AGC settle)
#define PPM_DC_GUARD_HZ   300.0  // ignore |f| below this (I/Q DC-offset spike)
#define PPM_MIN_SNR       40.0   // peak / median bin power (~14 dB over the mean)
#define PPM_NOISE_MIN_HZ  250.0  // the median is taken over at least ±this
#define PPM_AGREE_HZ      1.5    // a frame further than this from the median disagrees
#define PPM_LIMIT         500.0  // the ppm range the setting (and the search) spans

static GMutex ppm_mtx;
static volatile gint ppm_measuring;   // atomic fast-path flag for the tap

static RECEIVER *meas_rx;
static double    meas_base;           // carrier − lo_a (Hz), the ppm scaling base
static double    meas_ppm0;           // ppm value when the run started
static double    meas_fs;             // decimated rate the FFT sees
static int       meas_dec;            // CIC decimation factor
static double    meas_gain;           // D^order * scale: CIC output back to units
static double    win_lo, win_hi;      // where the carrier may be, baseband Hz
static char      meas_label[80];      // station name, for the progress readout

// RX state saved at start so the operator's radio can be put back afterwards.
static RECEIVER *saved_rx;
static gboolean  saved_valid;
static long long saved_freq_a, saved_ctun_freq;
static int       saved_ctun, saved_mode, saved_filter;

// CIC state: integer and modular on purpose — a double integrator loses its low
// bits as it grows, an unsigned one wraps and the combs undo the wrap exactly.
static uint64_t cic_int_i[PPM_CIC_ORDER], cic_int_q[PPM_CIC_ORDER];
static uint64_t cic_comb_i[PPM_CIC_ORDER], cic_comb_q[PPM_CIC_ORDER];
static int      cic_phase;

static double fre[PPM_FFT_N];         // accumulation / FFT scratch (I in re, Q in im)
static double fim[PPM_FFT_N];
static double scratch[PPM_FFT_N];     // bin powers, sorted for the median
static double frame_off[PPM_FRAMES];  // carrier offset each valid frame found
static int    acc_n;
static int    frames_done;
static int    valid_frames;
static int    settle_left;

static gboolean have_result;
static gboolean result_ok;
static double   result_offset;        // residual carrier offset, Hz
static double   result_ppm;           // suggested new ppm
static char     status[160];

// In-place iterative radix-2 FFT (forward). Kept self-contained so ppm_cal has
// no dependency on the FT8/kiss or fftw builds.
static void fft_radix2(double *re, double *im, int n) {
  for(int i=1,j=0;i<n;i++) {
    int bit=n>>1;
    for(;j&bit;bit>>=1) j^=bit;
    j^=bit;
    if(i<j) {
      double t;
      t=re[i]; re[i]=re[j]; re[j]=t;
      t=im[i]; im[i]=im[j]; im[j]=t;
    }
  }
  for(int len=2;len<=n;len<<=1) {
    double ang=-2.0*M_PI/(double)len;
    double wr=cos(ang), wi=sin(ang);
    for(int i=0;i<n;i+=len) {
      double cwr=1.0, cwi=0.0;
      for(int k=0;k<len/2;k++) {
        int a=i+k, b=i+k+len/2;
        double vr=re[b]*cwr - im[b]*cwi;
        double vi=re[b]*cwi + im[b]*cwr;
        re[b]=re[a]-vr; im[b]=im[a]-vi;
        re[a]+=vr;      im[a]+=vi;
        double ncwr=cwr*wr - cwi*wi;
        cwi=cwr*wi + cwi*wr; cwr=ncwr;
      }
    }
  }
}

static int cmp_double(const void *a, const void *b) {
  double x=*(const double *)a, y=*(const double *)b;
  return (x>y)-(x<y);
}

// Analyse one filled frame (destroys re/im). Returns the carrier's baseband
// offset in Hz and whether a carrier was found in the search window.
static gboolean analyze_frame(double *re, double *im, double fs, double *off_hz) {
  const int N=PPM_FFT_N;
  for(int i=0;i<N;i++) {
    double w=0.5-0.5*cos(2.0*M_PI*(double)i/(double)(N-1));  // Hann
    re[i]*=w; im[i]*=w;
  }
  fft_radix2(re,im,N);

  const double bin_hz=fs/(double)N;
  // Noise region: the search window, widened to at least ±PPM_NOISE_MIN_HZ
  // about the expected offset so a narrow (LF) window still has bins to rank.
  double nlo=win_lo, nhi=win_hi;
  if(nlo>PPM_MEAS_OFFSET-PPM_NOISE_MIN_HZ) nlo=PPM_MEAS_OFFSET-PPM_NOISE_MIN_HZ;
  if(nhi<PPM_MEAS_OFFSET+PPM_NOISE_MIN_HZ) nhi=PPM_MEAS_OFFSET+PPM_NOISE_MIN_HZ;
  long b0=lround(nlo/bin_hz), b1=lround(nhi/bin_hz);
  if(b0<-(N/2-2)) b0=-(N/2-2);
  if(b1> (N/2-2)) b1= (N/2-2);

  int nn=0, pk=-1;
  double peak=-1.0;
  for(long b=b0; b<=b1; b++) {
    double f=(double)b*bin_hz;
    if(fabs(f)<PPM_DC_GUARD_HZ) continue;
    int m=(int)((b+N)%N);
    double p=re[m]*re[m]+im[m]*im[m];
    scratch[nn++]=p;
    if(f>=win_lo && f<=win_hi && p>peak) { peak=p; pk=m; }
  }
  *off_hz=0.0;
  if(pk<0 || nn<16) return FALSE;
  qsort(scratch,(size_t)nn,sizeof(double),cmp_double);
  double median=scratch[nn/2];
  if(!(median>0.0) || peak/median<PPM_MIN_SNR) return FALSE;

  int m0=(pk+N-1)%N, m2=(pk+1)%N;
  double y0=sqrt(re[m0]*re[m0]+im[m0]*im[m0]);
  double y1=sqrt(peak);
  double y2=sqrt(re[m2]*re[m2]+im[m2]*im[m2]);
  double denom=y0-2.0*y1+y2;
  double delta=(denom!=0.0)?0.5*(y0-y2)/denom:0.0;
  if(delta> 0.5) delta= 0.5;
  if(delta<-0.5) delta=-0.5;
  double pos=(double)pk+delta;
  double sf=(pos<=N/2)?pos:pos-(double)N;
  *off_hz=sf*bin_hz;
  return TRUE;
}

// Compute the result and stop. Caller holds ppm_mtx.
static void finalize(void) {
  gboolean ok=FALSE;
  double residual=0.0, spread=0.0;
  int agree=0;

  if(valid_frames>=PPM_MIN_AGREE) {
    double sorted[PPM_FRAMES];
    memcpy(sorted,frame_off,sizeof(double)*(size_t)valid_frames);
    qsort(sorted,(size_t)valid_frames,sizeof(double),cmp_double);
    double med=sorted[valid_frames/2];
    double tol=PPM_AGREE_HZ;
    double bin_hz=meas_fs/(double)PPM_FFT_N;
    if(tol<0.75*bin_hz) tol=0.75*bin_hz;
    double sum=0.0;
    for(int i=0;i<valid_frames;i++) {
      double d=fabs(frame_off[i]-med);
      if(d>spread) spread=d;
      if(d<=tol) { sum+=frame_off[i]; agree++; }
    }
    if(agree>=PPM_MIN_AGREE) {
      ok=TRUE;
      residual=sum/(double)agree-PPM_MEAS_OFFSET;
    }
  }

  double newppm=meas_ppm0;
  if(ok) {
    newppm=meas_ppm0 + residual/meas_base*1.0e6;
    if(newppm> PPM_LIMIT) newppm= PPM_LIMIT;
    if(newppm<-PPM_LIMIT) newppm=-PPM_LIMIT;
    snprintf(status,sizeof(status),
             "Done: offset %+.1f Hz   ppm %+.3f \342\206\222 %+.3f",
             residual, meas_ppm0, newppm);
  } else if(valid_frames<PPM_MIN_AGREE) {
    snprintf(status,sizeof(status),
             "No carrier detected (%d/%d frames) \342\200\224 ppm unchanged",
             valid_frames,PPM_FRAMES);
  } else {
    snprintf(status,sizeof(status),
             "Carrier unstable (%d/%d frames agree, spread %.1f Hz) \342\200\224 ppm unchanged",
             agree,PPM_FRAMES,spread);
  }
  log_info("ppm_cal: %s\n",status);
  result_offset=residual;
  result_ppm=newppm;
  result_ok=ok;
  have_result=TRUE;
  g_atomic_int_set(&ppm_measuring,0);
}

gboolean ppm_cal_measuring(void) {
  return g_atomic_int_get(&ppm_measuring)!=0;
}

void ppm_cal_restore_rx(void) {
  if(!saved_valid) return;
  RECEIVER *rx=saved_rx;
  saved_valid=FALSE;
  saved_rx=NULL;
  if(rx==NULL) return;
  rx->frequency_a=saved_freq_a;
  rx->ctun=saved_ctun;
  rx->ctun_frequency=saved_ctun_freq;
  receiver_mode_changed(rx,saved_mode);
  receiver_filter_changed(rx,saved_filter);
  frequency_changed(rx);
}

void ppm_cal_measure_cancel(void) {
  gboolean was=g_atomic_int_get(&ppm_measuring)!=0;
  g_atomic_int_set(&ppm_measuring,0);
  g_mutex_lock(&ppm_mtx);
  meas_rx=NULL;
  if(was) g_strlcpy(status,"Cancelled",sizeof(status));
  g_mutex_unlock(&ppm_mtx);
  ppm_cal_restore_rx();
}

// The receiver being measured is going away (delete_receiver). Stop the run and
// drop both cached pointers WITHOUT the usual restore: putting the operator's
// VFO/mode/filter back would mean writing through the very receiver that is
// being freed. The measurement is abandoned, which is the only honest outcome —
// its whole reference is the carrier that receiver was parked on.
void ppm_cal_forget_receiver(RECEIVER *rx) {
  if(rx==NULL) return;
  g_atomic_int_set(&ppm_measuring,0);
  g_mutex_lock(&ppm_mtx);
  if(meas_rx==rx) {
    meas_rx=NULL;
    g_strlcpy(status,"Cancelled (receiver closed)",sizeof(status));
  }
  g_mutex_unlock(&ppm_mtx);
  if(saved_rx==rx) { saved_rx=NULL; saved_valid=FALSE; }
}

gboolean ppm_cal_measure_start(RADIO *r) {
  if(g_atomic_int_get(&ppm_measuring)) return FALSE;
  RECEIVER *rx=r->active_receiver;
  if(rx==NULL || rx->sample_rate<=0) return FALSE;
  const PPM_STATION *st=ppm_station(r->ppm_ref_station);
  if(st==NULL) return FALSE;
  double base=(double)(st->freq - rx->lo_a);
  if(!(base>0.0)) return FALSE;        // a converter LO above the station

  g_mutex_lock(&ppm_mtx);
  meas_rx=rx;
  meas_base=base;
  meas_ppm0=r->ppm_correction_value;
  meas_dec=rx->sample_rate/PPM_DEC_RATE;
  if(meas_dec<1) meas_dec=1;
  meas_fs=(double)rx->sample_rate/(double)meas_dec;
  meas_gain=PPM_CIC_SCALE;
  for(int s=0;s<PPM_CIC_ORDER;s++) meas_gain*=(double)meas_dec;
  // Where a ppm value inside ±PPM_LIMIT can put the carrier:
  // residual = (p_new − p0)·B/1e6, about the parking offset.
  win_lo=PPM_MEAS_OFFSET+(-PPM_LIMIT-meas_ppm0)*base/1.0e6;
  win_hi=PPM_MEAS_OFFSET+( PPM_LIMIT-meas_ppm0)*base/1.0e6;
  if(win_lo<-0.45*meas_fs) win_lo=-0.45*meas_fs;
  if(win_hi> 0.45*meas_fs) win_hi= 0.45*meas_fs;
  memset(cic_int_i,0,sizeof(cic_int_i));   memset(cic_int_q,0,sizeof(cic_int_q));
  memset(cic_comb_i,0,sizeof(cic_comb_i)); memset(cic_comb_q,0,sizeof(cic_comb_q));
  cic_phase=0;
  acc_n=0; frames_done=0; valid_frames=0; settle_left=PPM_SETTLE;
  have_result=FALSE; result_ok=FALSE; result_offset=0.0; result_ppm=meas_ppm0;
  g_strlcpy(meas_label,st->name,sizeof(meas_label));
  snprintf(status,sizeof(status),"Measuring %s\342\200\246",st->name);
  g_mutex_unlock(&ppm_mtx);
  log_info("ppm_cal: %s, span %d Hz / %d -> %.0f Hz, search %+.0f..%+.0f Hz\n",
           st->name,rx->sample_rate,meas_dec,meas_fs,win_lo,win_hi);

  // Remember where the operator was so we can put the radio back afterwards.
  saved_rx=rx;
  saved_freq_a=rx->frequency_a;
  saved_ctun=rx->ctun;
  saved_ctun_freq=rx->ctun_frequency;
  saved_mode=rx->mode_a;
  saved_filter=rx->filter_a;
  saved_valid=TRUE;

  // Retune so the carrier lands at +PPM_MEAS_OFFSET in the baseband spectrum.
  rx->frequency_a=st->freq-(long long)PPM_MEAS_OFFSET;
  rx->ctun=0;
  rx->ctun_frequency=rx->frequency_a;
  receiver_mode_changed(rx,CWU);
  frequency_changed(rx);

  g_atomic_int_set(&ppm_measuring,1);   // arm the tap only after the retune
  return TRUE;
}

void ppm_cal_measure_poll(gboolean *done, char *s, int sz,
                          double *off, double *sugg, gboolean *ok) {
  g_mutex_lock(&ppm_mtx);
  if(s!=NULL && sz>0) g_strlcpy(s,status,sz);
  if(done!=NULL) *done=have_result;
  if(off!=NULL)  *off=result_offset;
  if(sugg!=NULL) *sugg=result_ppm;
  if(ok!=NULL)   *ok=result_ok;
  g_mutex_unlock(&ppm_mtx);
}

static inline uint64_t cic_in(double x) {
  if(x> PPM_CIC_CLAMP) x= PPM_CIC_CLAMP;
  if(x<-PPM_CIC_CLAMP) x=-PPM_CIC_CLAMP;
  if(x!=x) x=0.0;                       // NaN
  return (uint64_t)(int64_t)llrint(x*PPM_CIC_SCALE);
}

static inline double cic_out(uint64_t *comb, uint64_t y) {
  for(int s=0;s<PPM_CIC_ORDER;s++) {
    uint64_t t=y;
    y-=comb[s];
    comb[s]=t;
  }
  return (double)(int64_t)y/meas_gain;
}

void ppm_cal_iq_feed(RECEIVER *rx, const double *iq, int n_frames) {
  if(!g_atomic_int_get(&ppm_measuring)) return;   // cheap fast-path
  g_mutex_lock(&ppm_mtx);
  if(rx!=meas_rx || !g_atomic_int_get(&ppm_measuring)) {
    g_mutex_unlock(&ppm_mtx);
    return;
  }
  for(int k=0;k<n_frames;k++) {
    // (Q, I) — the receiver buffer's order, see the sign note above.
    uint64_t vi=cic_in(iq[2*k+1]);
    uint64_t vq=cic_in(iq[2*k]);
    for(int s=0;s<PPM_CIC_ORDER;s++) {
      cic_int_i[s]+=vi; vi=cic_int_i[s];
      cic_int_q[s]+=vq; vq=cic_int_q[s];
    }
    if(++cic_phase<meas_dec) continue;
    cic_phase=0;
    fre[acc_n]=cic_out(cic_comb_i,vi);
    fim[acc_n]=cic_out(cic_comb_q,vq);
    acc_n++;
    if(acc_n>=PPM_FFT_N) {
      acc_n=0;
      if(settle_left>0) {
        settle_left--;
        continue;
      }
      double off;
      if(analyze_frame(fre,fim,meas_fs,&off)) frame_off[valid_frames++]=off;
      frames_done++;
      snprintf(status,sizeof(status),"Measuring %s  %d/%d",
               meas_label,frames_done,PPM_FRAMES);
      if(frames_done>=PPM_FRAMES) {
        finalize();   // overwrites status with the result line
        break;
      }
    }
  }
  g_mutex_unlock(&ppm_mtx);
}
