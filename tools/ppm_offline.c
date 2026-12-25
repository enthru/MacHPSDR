/* PPM-calibration offline harness.
 *
 * ppm_cal.c measures a time-standard carrier off the raw I/Q and WRITES the
 * result into the radio's oscillator correction, which every protocol then
 * applies to every frequency it commands.  A wrong answer is not confined to
 * the measurement: it detunes the whole radio, and the next run measures from
 * the detuned place.
 *
 * It shipped writing -500 ppm (the clamp) whenever the station was absent: the
 * peak was searched across the whole span against a "peak/mean >= 10" gate,
 * and the largest of 32768 bins of pure noise is ~ln(32768) = 10.4 times the
 * mean, so noise "found a carrier" in every frame, kHz away from where one can
 * be.  So the negative controls here are the point, not a formality:
 *
 *   - noise alone, at a narrow and a wide span, must report "no carrier" and
 *     leave the ppm where it was;
 *   - a strong carrier OUTSIDE the window a +-500 ppm error can reach (a
 *     broadcaster elsewhere in the span) must be ignored, with or without the
 *     station present;
 *   - a line that wanders from frame to frame must be refused as unstable;
 *
 * and the positive cases pin the sign of the closed loop (a flipped I/Q order
 * reports +e for a -e error, i.e. doubles the error instead of removing it) and
 * the result at four spans, through the CIC decimator: 192 kHz (D=4), the
 * Pluto's 2.304 MHz (D=48), the HackRF's 2 MHz (D=41, a non-integer rate), and
 * 9.6 MHz (D=200, where the integer integrators grow the most).
 *
 *   make ppm-offline && ./ppm_offline --selftest
 *
 * Exit status 0 = every case passed.
 */

#include <gtk/gtk.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "receiver.h"
#include "transmitter.h"
#include "wideband.h"
#include "discovered.h"
#include "adc.h"
#include "dac.h"
#include "radio.h"
#include "mode.h"
#include "ppm_cal.h"
#include "log.h"

RADIO *radio;

// ---- the application, reduced to what ppm_cal.c reaches for ----------------
void receiver_mode_changed(RECEIVER *rx,int mode) { rx->mode_a=mode; }
void receiver_filter_changed(RECEIVER *rx,int filter) { rx->filter_a=filter; }
void frequency_changed(RECEIVER *rx) { (void)rx; }

// ---- signal ------------------------------------------------------------------
static uint64_t rng=0x9E3779B97F4A7C15ULL;
static double urand(void) {
  rng^=rng<<13; rng^=rng>>7; rng^=rng<<17;
  return ((double)(rng>>11)+0.5)*(1.0/9007199254740992.0);
}
static double gauss(void) {
  return sqrt(-2.0*log(urand()))*cos(2.0*M_PI*urand());
}

typedef struct {
  int    rate;
  int    station;        // index into ppm_cal's table
  double true_ppm;       // the radio's real clock error e (ppm)
  double ppm0;           // the correction already set
  double amp;            // station carrier amplitude (0 = absent)
  double noise;          // per-component noise sigma
  double intr_hz;        // a second carrier at this baseband offset (0 = none)
  double intr_amp;
  double wander_hz;      // the station line jumps by up to +-this every ~0.7 s
} CASE;

typedef struct { gboolean ok; double ppm; char status[160]; } RESULT;

static RESULT run(const CASE *c) {
  static RADIO r;
  static RECEIVER rx;
  memset(&r,0,sizeof(r));
  memset(&rx,0,sizeof(rx));
  radio=&r;
  r.active_receiver=&rx;
  r.ppm_ref_station=c->station;
  r.ppm_correction_value=c->ppm0;
  rx.sample_rate=c->rate;
  rx.lo_a=0;

  RESULT res={FALSE,c->ppm0,""};
  if(!ppm_cal_measure_start(&r)) { g_strlcpy(res.status,"did not start",sizeof(res.status)); return res; }
  const PPM_STATION *st=ppm_station(c->station);
  double B=(double)st->freq;
  // Where the hardware really puts the carrier: commanded (st - 1500) runs at
  // (1+e)(1+p) of itself, so the carrier sits 1500 - B(p+e)/1e6 above the LO.
  double f_st=1500.0-B*(c->ppm0+c->true_ppm)/1.0e6;

  enum { BLK=1024 };
  static double iq[2*BLK];
  double ph=0.0, ph2=0.0, wander=0.0;
  long long n=0, max_n=(long long)c->rate*30LL;
  long long hop=(long long)(c->rate*0.7);
  while(ppm_cal_measuring() && n<max_n) {
    for(int k=0;k<BLK;k++,n++) {
      if(c->wander_hz>0.0 && n%hop==0) wander=(2.0*urand()-1.0)*c->wander_hz;
      double i=c->noise*gauss(), q=c->noise*gauss();
      if(c->amp>0.0) {
        i+=c->amp*cos(ph); q+=c->amp*sin(ph);
        ph+=2.0*M_PI*(f_st+wander)/(double)c->rate;
        if(ph>M_PI) ph-=2.0*M_PI;
      }
      if(c->intr_amp>0.0) {
        i+=c->intr_amp*cos(ph2); q+=c->intr_amp*sin(ph2);
        ph2+=2.0*M_PI*c->intr_hz/(double)c->rate;
        if(ph2>M_PI) ph2-=2.0*M_PI;
      }
      // (Q, I): the receiver buffer's order.
      iq[2*k]=q;
      iq[2*k+1]=i;
    }
    ppm_cal_iq_feed(&rx,iq,BLK);
  }
  gboolean done=FALSE;
  double off=0.0;
  ppm_cal_measure_poll(&done,res.status,sizeof(res.status),&off,&res.ppm,&res.ok);
  if(!done) { res.ok=FALSE; g_strlcpy(res.status,"never finished",sizeof(res.status)); }
  ppm_cal_restore_rx();
  return res;
}

static int failures=0;

static void expect_ppm(const char *what,const CASE *c,double want,double tol) {
  RESULT r=run(c);
  int pass=r.ok && fabs(r.ppm-want)<=tol;
  printf("  %-52s %s  got %+.3f want %+.3f  [%s]\n",what,pass?"OK":"FAILED",r.ppm,want,r.status);
  if(!pass) failures++;
}

static void expect_refused(const char *what,const CASE *c) {
  RESULT r=run(c);
  int pass=!r.ok && r.ppm==c->ppm0;
  printf("  %-52s %s  [%s]\n",what,pass?"OK":"FAILED",r.status);
  if(!pass) failures++;
}

int main(int argc,char **argv) {
  if(argc<2 || strcmp(argv[1],"--selftest")!=0) {
    fprintf(stderr,"usage: %s --selftest\n",argv[0]);
    return 2;
  }
  log_set_level(LOG_LEVEL_ERROR);
  const int RWM10=1, MSF=14;

  printf("carrier found and the loop's sign:\n");
  CASE a={ .rate=192000,  .station=RWM10, .true_ppm=+12.3, .ppm0=0.0,   .amp=0.01, .noise=0.01 };
  expect_ppm("192 kHz, +12.3 ppm clock, from 0",&a,-12.3,0.05);
  CASE b=a; b.ppm0=-12.3;
  expect_ppm("192 kHz, already corrected: stays put",&b,-12.3,0.05);
  CASE c2={ .rate=2304000, .station=RWM10, .true_ppm=-37.0, .ppm0=+5.0, .amp=0.01, .noise=0.01 };
  expect_ppm("2.304 MHz (D=48), -37 ppm, from +5",&c2,+37.0,0.05);
  CASE d={ .rate=2000000, .station=RWM10, .true_ppm=+80.0, .ppm0=0.0, .amp=0.01, .noise=0.01 };
  expect_ppm("2 MHz (D=41, non-integer rate), +80 ppm",&d,-80.0,0.05);
  CASE e={ .rate=9600000, .station=RWM10, .true_ppm=+3.0, .ppm0=0.0, .amp=0.01, .noise=0.01 };
  expect_ppm("9.6 MHz (D=200), +3 ppm",&e,-3.0,0.05);
  CASE lf={ .rate=192000, .station=MSF, .true_ppm=+20.0, .ppm0=0.0, .amp=0.01, .noise=0.01 };
  expect_ppm("MSF 60 kHz, +20 ppm (a 1.2 Hz residual)",&lf,-20.0,3.0);
  CASE h=a; h.intr_hz=40000.0; h.intr_amp=0.3;
  expect_ppm("station + 30x louder carrier 40 kHz away",&h,-12.3,0.05);

  printf("negative controls -- each must leave the ppm untouched:\n");
  CASE n1={ .rate=192000,  .station=RWM10, .ppm0=+4.0, .noise=0.01 };
  expect_refused("192 kHz, noise only",&n1);
  CASE n2=n1; n2.rate=1920000;
  expect_refused("1.92 MHz, noise only",&n2);
  CASE n3=n1; n3.rate=9600000;
  expect_refused("9.6 MHz, noise only",&n3);
  CASE g=n1; g.intr_hz=40000.0; g.intr_amp=0.3;
  expect_refused("no station, strong carrier 40 kHz away",&g);
  CASE g2=n1; g2.rate=1920000; g2.intr_hz=-300000.0; g2.intr_amp=0.3;
  expect_refused("no station, strong carrier 300 kHz away",&g2);
  CASE w=a; w.wander_hz=40.0;
  expect_refused("a line wandering +-40 Hz frame to frame",&w);

  if(failures) { printf("ppm_offline: %d FAILED\n",failures); return 1; }
  printf("ppm_offline: all cases passed\n");
  return 0;
}
