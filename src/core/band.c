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

#include <gtk/gtk.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "agc.h"
#include "mode.h"
#include "filter.h"
#include "bandstack.h"
#include "band.h"
#include "discovered.h"
#include "bpsk.h"
#include "receiver.h"
#include "transmitter.h"
#include "wideband.h"
#include "adc.h"
#include "dac.h"
#include "radio.h"
#include "main.h"
#include "alex.h"
#include "property.h"
#include "qo100.h"
#include "log.h"


int band=band20;
int xvtr_band=BANDS;


/* --------------------------------------------------------------------------*/
/**
* @brief bandstack
*/
/* ----------------------------------------------------------------------------*/
BANDSTACK_ENTRY bandstack_entries2200[] =
    {{135800,CWL,F6,-2800,-200,-2800,-200},
     {137100,CWL,F6,-2800,-200,-2800,-200}};

BANDSTACK_ENTRY bandstack_entries630[] =
    {{472100LL,CWL,F6,-2800,-200,-2800,-200},
     {475100LL,CWL,F6,-2800,-200,-2800,-200}};

BANDSTACK_ENTRY bandstack_entries160[] =
    {{1810000LL,CWL,F6,-2800,-200,-2800,-200},
     {1835000LL,CWU,F6,-2800,-200,-2800,-200},
     {1845000LL,USB,F5,-2800,-200,-2800,-200}};

BANDSTACK_ENTRY bandstack_entries80[] =
    {{3501000LL,CWL,F6,-2800,-200,-2800,-200},
     {3751000LL,LSB,F5,-2800,-200,-2800,-200},
     {3850000LL,LSB,F5,-2800,-200,-2800,-200}};

BANDSTACK_ENTRY bandstack_entries60_OTHER[] =
    {{5332000LL,USB,F5,-2800,-200,-2800,-200},
     {5348000LL,USB,F5,-2800,-200,-2800,-200},
     {5358500LL,USB,F5,-2800,-200,-2800,-200},
     {5373000LL,USB,F5,-2800,-200,-2800,-200},
     {5405000LL,USB,F5,-2800,-200,-2800,-200}};

BANDSTACK_ENTRY bandstack_entries60_UK[] =
    {{5261250LL,USB,F5,-2800,-200,-2800,-200},
     {5280000LL,USB,F5,-2800,-200,-2800,-200},
     {5290250LL,USB,F5,-2800,-200,-2800,-200},
     {5302500LL,USB,F5,-2800,-200,-2800,-200},
     {5318000LL,USB,F5,-2800,-200,-2800,-200},
     {5335500LL,USB,F5,-2800,-200,-2800,-200},
     {5356000LL,USB,F5,-2800,-200,-2800,-200},
     {5368250LL,USB,F5,-2800,-200,-2800,-200},
     {5380000LL,USB,F5,-2800,-200,-2800,-200},
     {5398250LL,USB,F5,-2800,-200,-2800,-200},
     {5405000LL,USB,F5,-2800,-200,-2800,-200}};

BANDSTACK_ENTRY bandstack_entries40[] =
    {{7001000LL,CWL,F6,-2800,-200,-2800,-200},
     {7152000LL,LSB,F5,-2800,-200,-2800,-200},
     {7255000LL,LSB,F5,-2800,-200,-2800,-200}};

BANDSTACK_ENTRY bandstack_entries30[] =
    {{10120000LL,CWU,F6,200,2800,200,2800},
     {10130000LL,CWU,F6,200,2800,200,2800},
     {10140000LL,CWU,F6,200,2800,200,2800}};

BANDSTACK_ENTRY bandstack_entries20[] =
    {{14010000LL,CWU,F6,200,2800,200,2800},
     {14150000LL,USB,F5,200,2800,200,2800},
     {14230000LL,USB,F5,200,2800,200,2800},
     {14336000LL,USB,F5,200,2800,200,2800}};

BANDSTACK_ENTRY bandstack_entries17[] =
    {{18068600LL,CWU,F6,200,2800,200,2800},
     {18125000LL,USB,F5,200,2800,200,2800},
     {18140000LL,USB,F5,200,2800,200,2800}};

BANDSTACK_ENTRY bandstack_entries15[] =
    {{21001000LL,CWU,F6,200,2800,200,2800},
     {21255000LL,USB,F5,200,2800,200,2800},
     {21300000LL,USB,F5,200,2800,200,2800}};

BANDSTACK_ENTRY bandstack_entries12[] =
    {{24895000LL,CWU,F6,200,2800,200,2800},
     {24900000LL,USB,F5,200,2800,200,2800},
     {24910000LL,USB,F5,200,2800,200,2800}};

/* 27 MHz Citizens Band: the CEPT 40-channel plan (26.965-27.405 MHz), the
   one the European/Russian "C" grid also uses. Channel 9 AM (emergency),
   channel 19 FM (road), channel 38 LSB (where SSB lives by convention). */
BANDSTACK_ENTRY bandstack_entriesCB[] =
    {{27065000LL,AM,F3,-6000,6000,-6000,6000},
     {27185000LL,FMN,F1,200,2800,200,2800},
     {27385000LL,LSB,F5,-2800,-200,-2800,-200}};

BANDSTACK_ENTRY bandstack_entries10[] =
    {{28010000LL,CWU,F6,200,2800,200,2800},
     {28300000LL,USB,F5,200,2800,200,2800},
     {28400000LL,USB,F5,200,2800,200,2800}};

BANDSTACK_ENTRY bandstack_entries6[] =
    {{50010000LL,CWU,F6,200,2800,200,2800},
     {50125000LL,USB,F5,200,2800,200,2800},
     {50200000LL,USB,F5,200,2800,200,2800}};

#ifdef SOAPYSDR
BANDSTACK_ENTRY bandstack_entries70[] =
    {{70010000LL,CWU,F6,200,2800,200,2800},
     {70200000LL,USB,F5,200,2800,200,2800},
     {70250000LL,USB,F5,200,2800,200,2800}};

BANDSTACK_ENTRY bandstack_entries144[] =
    {{144010000LL,CWU,F6,200,2800,200,2800},
     {144200000LL,USB,F5,200,2800,200,2800},
     {144250000LL,USB,F5,200,2800,200,2800},
     {145600000LL,FMN,F1,200,2800,200,2800},
     {145725000LL,FMN,F1,200,2800,200,2800},
     {145900000LL,FMN,F1,200,2800,200,2800}};

BANDSTACK_ENTRY bandstack_entries220[] =
    {{220010000LL,CWU,F6,200,2800,200,2800},
     {220200000LL,USB,F5,200,2800,200,2800},
     {220250000LL,USB,F5,200,2800,200,2800}};

BANDSTACK_ENTRY bandstack_entries430[] =
    {{430010000LL,CWU,F6,200,2800,200,2800},
     {432100000LL,USB,F5,200,2800,200,2800},
     {432300000LL,USB,F5,200,2800,200,2800}};

BANDSTACK_ENTRY bandstack_entries902[] =
    {{902010000LL,CWU,F6,200,2800,200,2800},
     {902100000LL,USB,F5,200,2800,200,2800},
     {902300000LL,USB,F5,200,2800,200,2800}};

BANDSTACK_ENTRY bandstack_entries1240[] =
    {{1240010000LL,CWU,F6,200,2800,200,2800},
     {1240100000LL,USB,F5,200,2800,200,2800},
     {1240300000LL,USB,F5,200,2800,200,2800}};

BANDSTACK_ENTRY bandstack_entries2300[] =
    {{2300010000LL,CWU,F6,200,2800,200,2800},
     {2300100000LL,USB,F5,200,2800,200,2800},
     {2300300000LL,USB,F5,200,2800,200,2800}};

BANDSTACK_ENTRY bandstack_entries3400[] =
    {{3400010000LL,CWU,F6,200,2800,200,2800},
     {3400100000LL,USB,F5,200,2800,200,2800},
     {3400300000LL,USB,F5,200,2800,200,2800}};

BANDSTACK_ENTRY bandstack_entriesAIR[] =
    {{118800000LL,AM,F3,200,2800,200,2800},
     {120000000LL,AM,F3,200,2800,200,2800},
     {121700000LL,AM,F3,200,2800,200,2800},
     {124100000LL,AM,F3,200,2800,200,2800},
     {126600000LL,AM,F3,200,2800,200,2800},
     {136500000LL,AM,F3,200,2800,200,2800}};
#endif

BANDSTACK_ENTRY bandstack_entriesGEN[] =
    {{909000LL,AM,F3,-6000,6000,-6000,60000},
     {5975000LL,AM,F3,-6000,6000,-6000,60000},
     {13845000LL,AM,F3,-6000,6000,-6000,60000}};

BANDSTACK_ENTRY bandstack_entriesWWV[] =
    {{2500000LL,SAM,F3,200,2800,200,2800},
     {5000000LL,SAM,F3,200,2800,200,2800},
     {10000000LL,SAM,F3,200,2800,200,2800},
     {15000000LL,SAM,F3,200,2800,200,2800},
     {20000000LL,SAM,F3,200,2800,200,2800}};

BANDSTACK bandstack2200={2,0,bandstack_entries2200};
BANDSTACK bandstack630={2,0,bandstack_entries630};
BANDSTACK bandstack160={3,1,bandstack_entries160};
BANDSTACK bandstack80={3,1,bandstack_entries80};
BANDSTACK bandstack60={11,1,bandstack_entries60_UK};
BANDSTACK bandstack40={3,1,bandstack_entries40};
BANDSTACK bandstack30={3,1,bandstack_entries30};
BANDSTACK bandstack20={4,1,bandstack_entries20};
BANDSTACK bandstack17={3,1,bandstack_entries17};
BANDSTACK bandstack15={3,1,bandstack_entries15};
BANDSTACK bandstack12={3,1,bandstack_entries12};
BANDSTACK bandstackCB={3,0,bandstack_entriesCB};
BANDSTACK bandstack10={3,1,bandstack_entries10};
BANDSTACK bandstack6={3,1,bandstack_entries6};
#ifdef SOAPYSDR
BANDSTACK bandstack70={3,1,bandstack_entries70};
BANDSTACK bandstack144={6,1,bandstack_entries144};
BANDSTACK bandstack220={3,1,bandstack_entries220};
BANDSTACK bandstack430={3,1,bandstack_entries430};
BANDSTACK bandstack902={3,1,bandstack_entries902};
BANDSTACK bandstack1240={3,1,bandstack_entries1240};
BANDSTACK bandstack2300={3,1,bandstack_entries2300};
BANDSTACK bandstack3400={3,1,bandstack_entries3400};
BANDSTACK bandstackAIR={6,1,bandstack_entriesAIR};
#endif
BANDSTACK bandstackWWV={5,1,bandstack_entriesWWV};
BANDSTACK bandstackGEN={3,1,bandstack_entriesGEN};
/* --------------------------------------------------------------------------*/
/**
* @brief xvtr
*/
/* ----------------------------------------------------------------------------*/

BANDSTACK_ENTRY bandstack_entries_xvtr_0[] =
    {{0LL,USB,F6,150,2550,150,2550},
     {0LL,USB,F6,150,2550,150,2550},
     {0LL,USB,F6,150,2550,150,2550}};
BANDSTACK_ENTRY bandstack_entries_xvtr_1[] =
    {{0LL,USB,F6,150,2550,150,2550},
     {0LL,USB,F6,150,2550,150,2550},
     {0LL,USB,F6,150,2550,150,2550}};
BANDSTACK_ENTRY bandstack_entries_xvtr_2[] =
    {{0LL,USB,F6,150,2550,150,2550},
     {0LL,USB,F6,150,2550,150,2550},
     {0LL,USB,F6,150,2550,150,2550}};
BANDSTACK_ENTRY bandstack_entries_xvtr_3[] =
    {{0LL,USB,F6,150,2550,150,2550},
     {0LL,USB,F6,150,2550,150,2550},
     {0LL,USB,F6,150,2550,150,2550}};
BANDSTACK_ENTRY bandstack_entries_xvtr_4[] =
    {{0LL,USB,F6,150,2550,150,2550},
     {0LL,USB,F6,150,2550,150,2550},
     {0LL,USB,F6,150,2550,150,2550}};
BANDSTACK_ENTRY bandstack_entries_xvtr_5[] =
    {{0LL,USB,F6,150,2550,150,2550},
     {0LL,USB,F6,150,2550,150,2550},
     {0LL,USB,F6,150,2550,150,2550}};
BANDSTACK_ENTRY bandstack_entries_xvtr_6[] =
    {{0LL,USB,F6,150,2550,150,2550},
     {0LL,USB,F6,150,2550,150,2550},
     {0LL,USB,F6,150,2550,150,2550}};
BANDSTACK_ENTRY bandstack_entries_xvtr_7[] =
    {{0LL,USB,F6,150,2550,150,2550},
     {0LL,USB,F6,150,2550,150,2550},
     {0LL,USB,F6,150,2550,150,2550}};

BANDSTACK bandstack_xvtr_0={3,0,bandstack_entries_xvtr_0};
BANDSTACK bandstack_xvtr_1={3,0,bandstack_entries_xvtr_1};
BANDSTACK bandstack_xvtr_2={3,0,bandstack_entries_xvtr_2};
BANDSTACK bandstack_xvtr_3={3,0,bandstack_entries_xvtr_3};
BANDSTACK bandstack_xvtr_4={3,0,bandstack_entries_xvtr_4};
BANDSTACK bandstack_xvtr_5={3,0,bandstack_entries_xvtr_5};
BANDSTACK bandstack_xvtr_6={3,0,bandstack_entries_xvtr_6};
BANDSTACK bandstack_xvtr_7={3,0,bandstack_entries_xvtr_7};



BAND bands[BANDS+XVTRS] =
    {{"2200",&bandstack2200,0,0,0,0,0,ALEX_ATTENUATION_0dB,53.0,135700LL,137800LL,0LL,0LL,0,-140,-60,20,-145,-65,1},
     {"630",&bandstack630,0,0,0,0,0,ALEX_ATTENUATION_0dB,53.0,472000LL,479000LL,0LL,0LL,0,-140,-60,20,-145,-65,1},
     {"160",&bandstack160,0,0,0,0,0,ALEX_ATTENUATION_0dB,53.0,1810000LL,2000000LL,0LL,0LL,0,-140,-60,20,-145,-65,1},
     {"80",&bandstack80,0,0,0,0,0,ALEX_ATTENUATION_0dB,53.0,3500000LL,4000000LL,0LL,0LL,0,-140,-60,20,-145,-65,1},
     {"60",&bandstack60,0,0,0,0,0,ALEX_ATTENUATION_0dB,53.0,5258500LL,5403500LL,0LL,0LL,0,-140,-60,20,-145,-65,1},
     {"40",&bandstack40,0,0,0,0,0,ALEX_ATTENUATION_0dB,53.0,7000000LL,7300000LL,0LL,0LL,0,-140,-60,20,-145,-65,1},
     {"30",&bandstack30,0,0,0,0,0,ALEX_ATTENUATION_0dB,53.0,10100000LL,10150000LL,0LL,0LL,0,-140,-60,20,-145,-65,1},
     {"20",&bandstack20,0,0,0,0,0,ALEX_ATTENUATION_0dB,53.0,14000000LL,14350000LL,0LL,0LL,0,-140,-60,20,-145,-65,1},
     {"17",&bandstack17,0,0,0,0,0,ALEX_ATTENUATION_0dB,53.0,18068000LL,18168000LL,0LL,0LL,0,-140,-60,20,-145,-65,1},
     {"15",&bandstack15,0,0,0,0,0,ALEX_ATTENUATION_0dB,53.0,21000000LL,21450000LL,0LL,0LL,0,-140,-60,20,-145,-65,1},
     {"12",&bandstack12,0,0,0,0,0,ALEX_ATTENUATION_0dB,53.0,24890000LL,24990000LL,0LL,0LL,0,-140,-60,20,-145,-65,1},
     {"CB",&bandstackCB,0,0,0,0,0,ALEX_ATTENUATION_0dB,53.0,26965000LL,27405000LL,0LL,0LL,0,-140,-60,20,-145,-65,1},
     {"10",&bandstack10,0,0,0,0,0,ALEX_ATTENUATION_0dB,53.0,28000000LL,29700000LL,0LL,0LL,0,-140,-60,20,-145,-65,1},
     {"6",&bandstack6,0,0,0,0,0,ALEX_ATTENUATION_0dB,53.0,50000000LL,54000000LL,0LL,0LL,0,-140,-60,20,-145,-65,1},
     {"GEN",&bandstackGEN,0,0,0,0,0,ALEX_ATTENUATION_0dB,53.0,0LL,0LL,0LL,0LL,1,-140,-60,20,-145,-65,1},
     {"WWV",&bandstackWWV,0,0,0,0,0,ALEX_ATTENUATION_0dB,53.0,0LL,0LL,0LL,0LL,1,-140,-60,20,-145,-65,1},     
#ifdef SOAPYSDR
     /* This row was two initialisers short of the twenty a BAND takes, and
        -Wno-missing-field-initializers is on, so nothing said a word: every
        value from errorLO down was reading the one meant for the field before
        it. The 4 m band came up with errorLO -140 Hz, disablePA -60 (i.e. the
        PA off), and a panadapter scale running from +20 dBm down to -145 --
        inverted, which draws nothing. Written out in full, with the Region 1
        allocation its band stack already sits in. */
     {"70",&bandstack70,0,0,0,0,0,ALEX_ATTENUATION_0dB,53.0,70000000LL,70500000LL,0LL,0LL,0,-140,-60,20,-145,-65,1},
     {"144",&bandstack144,0,0,0,0,0,ALEX_ATTENUATION_0dB,53.0,144000000LL,148000000LL,0LL,0LL,0,-140,-60,20,-145,-65,1},
     {"220",&bandstack220,0,0,0,0,0,ALEX_ATTENUATION_0dB,53.0,222000000LL,224980000LL,0LL,0LL,0,-140,-60,20,-145,-65,1},
     {"430",&bandstack430,0,0,0,0,0,ALEX_ATTENUATION_0dB,53.0,420000000LL,450000000LL,0LL,0LL,0,-140,-60,20,-145,-65,1},
     {"902",&bandstack902,0,0,0,0,0,ALEX_ATTENUATION_0dB,53.0,902000000LL,928000000LL,0LL,0LL,0,-140,-60,20,-145,-65,1},
     {"1240",&bandstack1240,0,0,0,0,0,ALEX_ATTENUATION_0dB,53.0,1240000000LL,1300000000LL,0LL,0LL,0,-140,-60,20,-145,-65,1},
     {"2300",&bandstack2300,0,0,0,0,0,ALEX_ATTENUATION_0dB,53.0,2300000000LL,2450000000LL,0LL,0LL,0,-140,-60,20,-145,-65,1},
     {"3400",&bandstack3400,0,0,0,0,0,ALEX_ATTENUATION_0dB,53.0,3400000000LL,3410000000LL,0LL,0LL,0,-140,-60,20,-145,-65,1},
     {"AIR",&bandstackAIR,0,0,0,0,0,ALEX_ATTENUATION_0dB,53.0,108000000LL,137000000LL,0LL,0LL,0,-140,-60,20,-145,-65,1},
#endif
// XVTRS
     {"",&bandstack_xvtr_0,0,0,0,0,0,ALEX_ATTENUATION_0dB,53.0,0LL,0LL,0LL,0LL,0,-140,-60,20,-145,-65,1},
     {"",&bandstack_xvtr_1,0,0,0,0,0,ALEX_ATTENUATION_0dB,53.0,0LL,0LL,0LL,0LL,0,-140,-60,20,-145,-65,1},
     {"",&bandstack_xvtr_2,0,0,0,0,0,ALEX_ATTENUATION_0dB,53.0,0LL,0LL,0LL,0LL,0,-140,-60,20,-145,-65,1},
     {"",&bandstack_xvtr_3,0,0,0,0,0,ALEX_ATTENUATION_0dB,53.0,0LL,0LL,0LL,0LL,0,-140,-60,20,-145,-65,1},
     {"",&bandstack_xvtr_4,0,0,0,0,0,ALEX_ATTENUATION_0dB,53.0,0LL,0LL,0LL,0LL,0,-140,-60,20,-145,-65,1},
     {"",&bandstack_xvtr_5,0,0,0,0,0,ALEX_ATTENUATION_0dB,53.0,0LL,0LL,0LL,0LL,0,-140,-60,20,-145,-65,1},
     {"",&bandstack_xvtr_6,0,0,0,0,0,ALEX_ATTENUATION_0dB,53.0,0LL,0LL,0LL,0LL,0,-140,-60,20,-145,-65,1},
     {"",&bandstack_xvtr_7,0,0,0,0,0,ALEX_ATTENUATION_0dB,53.0,0LL,0LL,0LL,0LL,0,-140,-60,20,-145,-65,1}
    };

/* The stored `title` is the band's IDENTITY, not a name to show a person: it is
   the value that goes into the props file, the string the QO-100 page finds its
   two transverter rows by, and -- on an XVTR row -- whatever the operator typed
   into Bands -> Transverters. It is also this table's own numbering, which
   carries no unit and changes what it measures halfway down the list: 2200
   through 6 are metres, 70 through 3400 are megahertz. So the band menu read
   "... 10, 6, 70, 144, 220, 430 ...", in which "70" -- the reading every
   operator on earth gives as 70 cm -- is the 4 m band at 70 MHz, sitting two
   rows above the one that really is 70 cm.
   band_display_name() is the single place a stored title becomes the name the
   band is called by. A row with no entry here (every XVTR slot, QO-100 RX and
   QO-100 TX among them) is its own name and comes back unchanged. */
static const char *const band_display_names[BANDS] =
    {"2200 m","630 m","160 m","80 m","60 m","40 m","30 m","20 m","17 m",
     "15 m","12 m","CB","10 m","6 m","GEN","WWV",
#ifdef SOAPYSDR
     "4 m","2 m","1.25 m","70 cm","33 cm","23 cm","13 cm","9 cm","AIR",
#endif
    };
/* Adding a band without naming it would silently shift every later name onto
   the wrong row -- the same class of mistake as the short initialiser above. */
_Static_assert(sizeof(band_display_names)/sizeof(band_display_names[0])==BANDS,
               "band_display_names must carry one name per band");

const char *band_display_name(int b) {
    if(b<0 || b>=BANDS+XVTRS) return "";
    if(b<BANDS) return band_display_names[b];
    return bands[b].title;
}

CHANNEL band_channels_60m_UK[UK_CHANNEL_ENTRIES] =
     {{5261250LL,5500LL},
      {5280000LL,8000LL},
      {5290250LL,3500LL},
      {5302500LL,9000LL},
      {5318000LL,10000LL},
      {5335500LL,5000LL},
      {5356000LL,4000LL},
      {5368250LL,12500LL},
      {5380000LL,4000LL},
      {5398250LL,6500LL},
      {5405000LL,3000LL}};

CHANNEL band_channels_60m_OTHER[OTHER_CHANNEL_ENTRIES] =
     {{5332000LL,2800LL},
      {5348000LL,2800LL},
      {5358500LL,2800LL},
      {5373000LL,2800LL},
      {5405000LL,2800LL}};

int channel_entries;
CHANNEL *band_channels_60m;

BANDSTACK *bandstack_get_bandstack(int band) {
    return bands[band].bandstack;
}

BANDSTACK_ENTRY *bandstack_get_bandstack_entry(int band,int entry) {
    BANDSTACK *bandstack=bands[band].bandstack;
    return &bandstack->entry[entry];
}

BANDSTACK_ENTRY *bandstack_entry_get_current(void) {
    BANDSTACK *bandstack=bands[band].bandstack;
    BANDSTACK_ENTRY *entry=&bandstack->entry[bandstack->current_entry];
    return entry;
}

BANDSTACK_ENTRY *bandstack_entry_next(void) {
    BANDSTACK *bandstack=bands[band].bandstack;
    bandstack->current_entry++;
    if(bandstack->current_entry>=bandstack->entries) {
        bandstack->current_entry=0;
    }
    BANDSTACK_ENTRY *entry=&bandstack->entry[bandstack->current_entry];
    return entry;
}

BANDSTACK_ENTRY *bandstack_entry_previous(void) {
    BANDSTACK *bandstack=bands[band].bandstack;
    bandstack->current_entry--;
    if(bandstack->current_entry<0) {
        bandstack->current_entry=bandstack->entries-1;
    }
    BANDSTACK_ENTRY *entry=&bandstack->entry[bandstack->current_entry];
    return entry;
}


int band_get_current(void) {
    return band;
}

BAND *band_get_current_band(void) {
    BAND *b=&bands[band];
    return b;
}

BAND *band_get_band(int b) {
    BAND *band=&bands[b];
    return band;
}

BAND *band_set_current(int b) {
    band=b;
    return &bands[b];
}

void bandSaveState(void) {
    char name[128];
    char value[128];
    BANDSTACK_ENTRY* entry;

    int b;
    int stack;
    for(b=0;b<BANDS+XVTRS;b++) {
      if(strlen(bands[b].title)>0) {
        sprintf(name,"band.%d.title",b);
        setProperty(name,bands[b].title);

        sprintf(value,"%d",bands[b].bandstack->entries);
        sprintf(name,"band.%d.entries",b);
        setProperty(name,value);

        sprintf(value,"%d",bands[b].bandstack->current_entry);
        sprintf(name,"band.%d.current",b);
        setProperty(name,value);

        sprintf(value,"%d",bands[b].preamp);
        sprintf(name,"band.%d.preamp",b);
        setProperty(name,value);

        sprintf(value,"%d",bands[b].alexRxAntenna);
        sprintf(name,"band.%d.alexRxAntenna",b);
        setProperty(name,value);

        sprintf(value,"%d",bands[b].alexTxAntenna);
        sprintf(name,"band.%d.alexTxAntenna",b);
        sprintf(name,"band.%d.alexTxAntenna",b);
        setProperty(name,value);

        sprintf(value,"%d",bands[b].alexAttenuation);
        sprintf(name,"band.%d.alexAttenuation",b);
        setProperty(name,value);

        sprintf(name,"band.%d.pa_calibration",b);
        setPropertyDouble(name,bands[b].pa_calibration);

        sprintf(value,"%d",bands[b].OCrx);
        sprintf(name,"band.%d.OCrx",b);
        setProperty(name,value);

        sprintf(value,"%d",bands[b].OCtx);
        sprintf(name,"band.%d.OCtx",b);
        setProperty(name,value);

        sprintf(value,"%lld",bands[b].frequencyMin);
        sprintf(name,"band.%d.frequencyMin",b);
        setProperty(name,value);

        sprintf(value,"%lld",bands[b].frequencyMax);
        sprintf(name,"band.%d.frequencyMax",b);
        setProperty(name,value);

        sprintf(value,"%lld",bands[b].frequencyLO);
        sprintf(name,"band.%d.frequencyLO",b);
        setProperty(name,value);

        sprintf(value,"%lld",bands[b].errorLO);
        sprintf(name,"band.%d.errorLO",b);
        setProperty(name,value);

        sprintf(value,"%d",bands[b].disablePA);
        sprintf(name,"band.%d.disablePA",b);
        setProperty(name,value);

        sprintf(value,"%d",bands[b].waterfall_low);
        sprintf(name,"band.%d.waterfall_low",b);
        setProperty(name,value);
        
        sprintf(value,"%d",bands[b].waterfall_high);
        sprintf(name,"band.%d.waterfall_high",b);
        setProperty(name,value);    
        
        sprintf(value,"%d",bands[b].waterfall_automatic);
        sprintf(name,"band.%d.waterfall_automatic",b);
        setProperty(name,value);         
            

        for(stack=0;stack<bands[b].bandstack->entries;stack++) {
            entry=bands[b].bandstack->entry;
            entry+=stack;

            sprintf(value,"%lld",entry->frequency);
            sprintf(name,"band.%d.stack.%d.a",b,stack);
            setProperty(name,value);

            sprintf(value,"%d",entry->mode);
            sprintf(name,"band.%d.stack.%d.mode",b,stack);
            setProperty(name,value);

            sprintf(value,"%d",entry->filter);
            sprintf(name,"band.%d.stack.%d.filter",b,stack);
            setProperty(name,value);

            sprintf(value,"%d",entry->var1Low);
            sprintf(name,"band.%d.stack.%d.var1Low",b,stack);
            setProperty(name,value);

            sprintf(value,"%d",entry->var1High);
            sprintf(name,"band.%d.stack.%d.var1High",b,stack);
            setProperty(name,value);

            sprintf(value,"%d",entry->var2Low);
            sprintf(name,"band.%d.stack.%d.var2Low",b,stack);
            setProperty(name,value);

            sprintf(value,"%d",entry->var2High);
            sprintf(name,"band.%d.stack.%d.var2High",b,stack);
            setProperty(name,value);

        }
      }
    }

    sprintf(value,"%d",band);
    setProperty("band",value);
}

void change_filters(void) {
  if(radio->filter_board == N2ADR) {  
    BAND *band;
    band = band_get_band(band160);
    band->OCrx = band->OCtx = 1;
    band = band_get_band(band80);
    band->OCrx = band->OCtx = 66;
    band = band_get_band(band60);
    band->OCrx = band->OCtx = 68;
    band = band_get_band(band40);
    band->OCrx=band->OCtx = 68;
    band = band_get_band(band30);
    band->OCrx=band->OCtx = 72;
    band = band_get_band(band20);
    band->OCrx=band->OCtx = 72;
    band = band_get_band(band17);
    band->OCrx = band->OCtx = 80;
    band = band_get_band(band15);
    band->OCrx = band->OCtx = 80;
    band = band_get_band(band12);
    band->OCrx=band->OCtx = 96;
    band = band_get_band(band10);
    band->OCrx = band->OCtx = 96;
    band = band_get_band(bandCB);
    band->OCrx = band->OCtx = 96;
  }
  else if (radio->filter_board == HL2_MRF101) {
    BAND *band;
    band = band_get_band(band160);
    band->OCrx = band->OCtx = 0;
    band = band_get_band(band80);
    band->OCrx = band->OCtx = 80;
    band = band_get_band(band60);
    band->OCrx = band->OCtx = 72;
    band = band_get_band(band40);
    band->OCrx=band->OCtx = 68;
    band = band_get_band(band30);
    band->OCrx=band->OCtx = 68;
    band = band_get_band(band20);
    band->OCrx=band->OCtx = 66;
    band = band_get_band(band17);
    band->OCrx = band->OCtx = 66;
    band = band_get_band(band15);
    band->OCrx = band->OCtx = 65;
    band = band_get_band(band12);
    band->OCrx=band->OCtx = 65;
    band = band_get_band(band10);
    band->OCrx = band->OCtx = 65;
    band = band_get_band(bandCB);
    band->OCrx = band->OCtx = 65;
  }
  else if (radio->filter_board == NONE) {
    for(int i = 0; i < BANDS; i++) {
      BAND *band = band_get_band(i);  
      band->OCrx = band->OCtx = 0;
    }
  }
}

/* Every band setting is persisted under its ROW NUMBER (band.<n>.*, "band",
   receiver[<ch>].band_a/_b), and the transverter slots are numbered after the
   built-in rows.  So inserting the CB row in front of 10 m moved every row from
   10 m down -- the transverter slots and QO-100 among them -- one place on, and
   a file written before it would hand 10 m's stacks to CB, 6 m's to 10 m, and
   each transverter's LO to its neighbour.
   A file is recognised as the old layout by what it says sits in the CB row:
   the built-in titles are written out, and before CB that row was "10".  That
   is a property of the file itself, so it holds in both directions -- a file an
   older build has saved over again reads as old again (a layout flag would be a
   key the older build carries back untouched, still claiming the new layout). */
#define BAND_LAYOUT_PRE_CB_FIRST bandCB   // old row numbers from here on are +1
static gboolean band_props_pre_cb=FALSE;

static int band_props_row(int b) {      // the row a band was stored under
  if(!band_props_pre_cb) return b;
  if(b==bandCB) return -1;               // nothing stored: CB keeps its defaults
  return b>bandCB ? b-1 : b;
}

static void band_props_migrate_index(const char *key) {
  char *value=getProperty((char *)key);
  if(value==NULL) return;
  int n=atoi(value);
  if(n<BAND_LAYOUT_PRE_CB_FIRST) return;
  char buf[16];
  snprintf(buf,sizeof(buf),"%d",n+1);
  setProperty((char *)key,buf);
}

void bandRestoreState(void) {
    char* value;
    int b;
    int stack;
    char name[128];
    BANDSTACK_ENTRY* entry;

    sprintf(name,"band.%d.title",bandCB);
    value=getProperty(name);
    band_props_pre_cb=(value!=NULL && strcmp(value,"10")==0);
    if(band_props_pre_cb) {
      log_info("bandRestoreState: settings predate the CB band; renumbering rows from 10 m on\n");
      // The row numbers stored OUTSIDE band.<n>.* are rewritten in the store
      // itself, so a receiver slot that is closed this session (whose keys are
      // only carried forward by retainProperties) is renumbered too.
      band_props_migrate_index("band");
      for(int ch=0;ch<64;ch++) {
        sprintf(name,"receiver[%d].band_a",ch);
        band_props_migrate_index(name);
        sprintf(name,"receiver[%d].band_b",ch);
        band_props_migrate_index(name);
      }
    }

    for(b=0;b<BANDS+XVTRS;b++) {
        const int row=band_props_row(b);
        if(row<0) continue;
        // The props file is a supported input for older versions and for hand
        // editing, so nothing read out of it may be trusted with a length or a
        // count: title is char[16] (a 250-byte line overran the BAND struct),
        // and `entries` indexes a COMPILE-TIME array (bandstack_entries160[3]
        // and friends) whose only bound is the count that is already there.
        sprintf(name,"band.%d.title",row);
        value=getProperty(name);
        if(value) g_strlcpy(bands[b].title,value,sizeof(bands[b].title));

        int capacity=bands[b].bandstack->entries;
        sprintf(name,"band.%d.entries",row);
        value=getProperty(name);
        if(value) {
          int n=atoi(value);
          if(n<0) n=0;
          if(n>capacity) n=capacity;
          bands[b].bandstack->entries=n;
        }

        sprintf(name,"band.%d.current",row);
        value=getProperty(name);
        if(value) {
          int n=atoi(value);
          if(n<0 || n>=bands[b].bandstack->entries) n=0;
          bands[b].bandstack->current_entry=n;
        }

        sprintf(name,"band.%d.preamp",row);
        value=getProperty(name);
        if(value) bands[b].preamp=atoi(value);

        sprintf(name,"band.%d.alexRxAntenna",row);
        value=getProperty(name);
        if(value) bands[b].alexRxAntenna=atoi(value);

        sprintf(name,"band.%d.alexTxAntenna",row);
        value=getProperty(name);
        if(value) bands[b].alexTxAntenna=atoi(value);

// fix bug so props file does not have to be deleted
        if(bands[b].alexTxAntenna>2) bands[b].alexTxAntenna=0;

        sprintf(name,"band.%d.alexAttenuation",row);
        value=getProperty(name);
        if(value) bands[b].alexAttenuation=atoi(value);

        sprintf(name,"band.%d.pa_calibration",row);
        value=getProperty(name);
        if(value) {
          bands[b].pa_calibration=propToDouble(value);
          if(bands[b].pa_calibration<38.8 || bands[b].pa_calibration>100.0) {
            bands[b].pa_calibration=38.8;
          }
        }

        sprintf(name,"band.%d.OCrx",row);
        value=getProperty(name);
        if(value) bands[b].OCrx=atoi(value);

        sprintf(name,"band.%d.OCtx",row);
        value=getProperty(name);
        if(value) bands[b].OCtx=atoi(value);

        sprintf(name,"band.%d.frequencyMin",row);
        value=getProperty(name);
        if(value) bands[b].frequencyMin=atoll(value);

        sprintf(name,"band.%d.frequencyMax",row);
        value=getProperty(name);
        if(value) bands[b].frequencyMax=atoll(value);

        sprintf(name,"band.%d.frequencyLO",row);
        value=getProperty(name);
        if(value) bands[b].frequencyLO=atoll(value);

        sprintf(name,"band.%d.errorLO",row);
        value=getProperty(name);
        if(value) bands[b].errorLO=atoll(value);

        sprintf(name,"band.%d.disablePA",row);
        value=getProperty(name);
        if(value) bands[b].disablePA=atoi(value);
        
        sprintf(name,"band.%d.waterfall_low",row);
        value=getProperty(name);
        if(value) bands[b].waterfall_low=atoi(value);
                
        sprintf(name,"band.%d.waterfall_high",row);
        value=getProperty(name);
        if(value) bands[b].waterfall_high=atoi(value);   
        
        sprintf(name,"band.%d.waterfall_automatic",row);
        value=getProperty(name);
        if(value) bands[b].waterfall_automatic=atoi(value);          
        
        for(stack=0;stack<bands[b].bandstack->entries;stack++) {
          entry=bands[b].bandstack->entry;
          entry+=stack;

          sprintf(name,"band.%d.stack.%d.a",row,stack);
          value=getProperty(name);
          if(value) entry->frequency=atoll(value);

          sprintf(name,"band.%d.stack.%d.mode",row,stack);
          value=getProperty(name);
          if(value) entry->mode=atoi(value);

          sprintf(name,"band.%d.stack.%d.filter",row,stack);
          value=getProperty(name);
          if(value) entry->filter=atoi(value);

          sprintf(name,"band.%d.stack.%d.var1Low",row,stack);
          value=getProperty(name);
          if(value) entry->var1Low=atoi(value);

          sprintf(name,"band.%d.stack.%d.var1High",row,stack);
          value=getProperty(name);
          if(value) entry->var1High=atoi(value);

          sprintf(name,"band.%d.stack.%d.var2Low",row,stack);
          value=getProperty(name);
          if(value) entry->var2Low=atoi(value);

          sprintf(name,"band.%d.stack.%d.var2High",row,stack);
          value=getProperty(name);
          if(value) entry->var2High=atoi(value);

        }
        
    }
    value=getProperty("band");
    if(value) band=atoi(value);
}

int band_xvtr_containing(gint64 f) {
  for(int b=BANDS;b<BANDS+XVTRS;b++) {
    BAND *xb=band_get_band(b);
    if(xb->title[0]=='\0' || xb->frequencyLO==0) continue;
    if(xb->frequencyMax<=xb->frequencyMin) continue;     // no range typed yet
    if(f>=xb->frequencyMin && f<=xb->frequencyMax) return b;
  }
  return -1;
}

int get_band_from_frequency(gint64 f) {
  int b;
  int found=band_xvtr_containing(f);
  // A transverter first: it is the operator's statement that this stretch of
  // the dial is received through a converter, and on a SoapySDR device a
  // built-in VHF row (144, 430, ...) covers the same frequencies and would
  // otherwise win by coming first in the table.
  if(found>=0) return found;

  for(b=0;b<BANDS+XVTRS;b++) {
    if ((b == band6) && (radio->hl2 != NULL)) continue;
    BAND *band=band_get_band(b);
    if(strlen(band->title)>0) {

      if(f>=band->frequencyMin && f<=band->frequencyMax) {
        found=b;
        break;
      }
    }
  }
  if (found < 0) found=bandGen;
  return found;
}

gboolean band_is_offered(int b) {
  if(b<0 || b>=BANDS+XVTRS || bands[b].title[0]=='\0') return FALSE;
#ifdef SOAPYSDR
  if(b>=band70 && b<=bandAIR &&
     (radio==NULL || radio->discovered==NULL ||
      radio->discovered->protocol!=PROTOCOL_SOAPYSDR)) return FALSE;
#endif
  return TRUE;
}

int next_band(int current_band) {
  int b=current_band+1;
  if(b>=BANDS) {
    b=bandWWV;
  } else {
    BAND *band=&bands[b];
    if(band->frequencyMin>radio->discovered->frequency_max) {
      b=bandGen;
    }
  }
  return b;
}

int previous_band(int current_band) {
  int b=current_band-1;
  if(b<0) {
    b=0;
  } else {
    BAND *band=&bands[b];
    while(band->frequencyMin>radio->discovered->frequency_max && b>0) {
      b--;
      band=&bands[b];
    }
  }
  return b;
}

void set_band(RECEIVER *rx,int band,int bs_entry) {
  /* LOCK stops the dial moving, and a band change is the largest move there is:
     it replaces frequency, mode and filter from the band stack in one step.  It
     is also the one that reaches the receiver by the most routes -- the band
     menu, band up/down on a keyboard shortcut or a MIDI encoder, and CAT's
     BD/BU/BS -- so the refusal belongs here rather than at each of them, which
     is where it was missing entirely while the LOCK tooltip promised it. */
  if(rx==NULL || rx->locked) return;
  const int from_band=rx->band_a;

  // save current bandstack
  BAND *b=&bands[rx->band_a];
  BANDSTACK *stack=b->bandstack;
  BANDSTACK_ENTRY *entry=&stack->entry[stack->current_entry];

  if(band!=rx->band_a || (band==rx->band_a && bs_entry!=stack->current_entry)) {
    entry->frequency=rx->frequency_a;
    entry->mode=rx->mode_a;
    entry->filter=rx->filter_a;
    b->frequencyLO=rx->lo_a;
    b->errorLO=rx->error_a;
  }

  // get the new bandstack
  if(band!=rx->band_a) {
    b->panadapter_low=rx->panadapter_low;
    b->panadapter_high=rx->panadapter_high;
    b->panadapter_step=rx->panadapter_step;
    b->waterfall_low=rx->waterfall_low;
    b->waterfall_high=rx->waterfall_high;
    b->waterfall_automatic=rx->waterfall_automatic;
    b=&bands[band];
    stack=b->bandstack;
  } else {
    //stack->current_entry++;
    //if(stack->current_entry>=stack->entries) stack->current_entry=0;
  }
  if(bs_entry!=-1) {
    stack->current_entry=bs_entry;
  }
  entry=&stack->entry[stack->current_entry];
  rx->frequency_a=entry->frequency;
  rx->mode_a=entry->mode;
  rx->filter_a=entry->filter;
  rx->lo_a=b->frequencyLO;
  rx->error_a=b->errorLO;
  rx->ctun=FALSE;
  rx->ctun_offset=0;

  rx->panadapter_low=b->panadapter_low;
  rx->panadapter_high=b->panadapter_high;
  rx->panadapter_step=b->panadapter_step;
  rx->waterfall_low=b->waterfall_low;
  rx->waterfall_high=b->waterfall_high;
  rx->waterfall_automatic=b->waterfall_automatic;

  receiver_band_changed(rx,band);

  /* The split belongs to the band where the band implies one.  Landing on the
     QO-100 downlink means working the transponder: SAT, VFO B on the matching
     uplink.  Leaving it for any other band drops a SAT/RSAT that only made
     sense there -- kept, it would key the transmitter on a 2.4 GHz VFO B (or
     whatever B held) while the dial reads 20 m.  A cross-band satellite pair set
     up by hand elsewhere is left alone: only a split QO-100 implied is undone. */
  if(qo100_band_is_downlink(band)) {
    qo100_pair_uplink(radio,rx);
    rx->split=SPLIT_SAT;
    rx->split_last=SPLIT_SAT;
  } else if(qo100_band_is_downlink(from_band) &&
            (rx->split==SPLIT_SAT || rx->split==SPLIT_RSAT)) {
    rx->split=SPLIT_OFF;
  }

  if(radio->transmitter) {
    if(radio->transmitter->rx==rx) {
      if(rx->split!=SPLIT_OFF) {
        transmitter_set_mode(radio->transmitter,rx->mode_b);
      } else {
        transmitter_set_mode(radio->transmitter,rx->mode_a);
      }
    }
  }
}
