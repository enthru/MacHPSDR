/* Headless smoke test for language selection, catalogue lookup and persistence. */
#include <glib.h>
#include <glib/gstdio.h>
#include <stdio.h>
#include <string.h>

#include "i18n.h"

int main(void) {
  GError *error=NULL;
  char *dir=g_dir_make_tmp("machpsdr-i18n-XXXXXX",&error);
  if(dir==NULL) {
    fprintf(stderr,"i18n: cannot create temp dir: %s\n",error->message);
    g_error_free(error);
    return 1;
  }

  i18n_init(dir);
  i18n_set_language(I18N_RU);
  if(strcmp(i18n_tr("Start Radio"),"Запустить радио")!=0) return 2;
  if(strcmp(i18n_tr("Configure"),"Настройки")!=0) return 8;
  if(strcmp(i18n_tr("Calibrate TX"),"Калибровка TX")!=0) return 9;
  if(strcmp(i18n_tr("Hide FT8 Panel"),"Скрыть панель FT8")!=0) return 10;
  /* FT8 panel controls, spelled exactly as ft8_panel.c builds them. */
  if(strcmp(i18n_tr("Clear DX"),"Сбросить DX")!=0) return 53;
  if(strcmp(i18n_tr("Erase each slot"),"Стирать каждый слот")!=0) return 54;
  if(strncmp(i18n_tr("Stop transmitting and forget the DX station: Tx1–Tx5 go blank and the "
    "QSO sequence starts over (Halt Tx keeps the station so you can resume)"),"Остановить",20)!=0) return 55;
  if(strncmp(i18n_tr("Erase the list every slot: when a new slot's first decodes arrive the "
    "previous slot's rows go, so the list shows only the latest slot"),"Стирать",14)!=0) return 56;
  /* Configure -> QSO Log, spelled as ft8_log_dialog.c builds it. */
  if(strcmp(i18n_tr("QSO Log"),"Журнал QSO")!=0) return 57;
  if(strcmp(i18n_tr("Resend selected (%d)"),"Отправить повторно (%d)")!=0) return 58;
  if(strcmp(i18n_tr("Open the settings window"),"Открыть окно настроек")!=0) return 11;
  if(strcmp(i18n_tr("AGC attack:"),"Атака AGC:")!=0) return 12;
  if(strcmp(i18n_tr("TX MONITOR"),"МОНИТОР TX")!=0) return 16;
  if(strcmp(i18n_tr("MIC & DRIVE"),"МИКРОФОН И МОЩНОСТЬ")!=0) return 17;
  if(strcmp(i18n_tr("Microphone Level"),"Уровень микрофона")!=0) return 18;
  if(strcmp(i18n_tr("Microphone Gain"),"Усиление микрофона")!=0) return 19;
  if(strcmp(i18n_tr("Drive"),"Мощность TX")!=0) return 20;
  if(strcmp(i18n_tr("Power out"),"Выходная мощность")!=0) return 23;
  if(strcmp(i18n_tr("Device rate:"),"Частота устройства:")!=0) return 24;
  if(strcmp(i18n_tr("Freetune:"),"Freetune:")!=0) return 25;
  if(strcmp(i18n_tr("Gain"),"Усиление")!=0) return 28;
  if(strcmp(i18n_tr("<b>Gain</b>"),"<b>Усиление</b>")!=0) return 38;
  if(strcmp(i18n_tr("Sample Rate"),"Частота дискретизации")!=0) return 39;
  if(strcmp(i18n_tr("Span"),"Полоса")!=0) return 40;
  if(strcmp(i18n_tr("Diversity"),"Diversity")!=0) return 41; /* kept as the term */
  if(strcmp(i18n_tr("Equalizer"),"Эквалайзер")!=0) return 42;
  if(strcmp(i18n_tr("Phase Rotator"),"Фазовращатель")!=0) return 43;
  if(strcmp(i18n_tr("TCI Server"),"Сервер TCI")!=0) return 44;
  if(strcmp(i18n_tr("Detector:"),"Детектор:")!=0) return 45;
  if(strcmp(i18n_tr("listening…"),"приём…")!=0) return 50;
  {
    /* A translated format must keep every %-specifier: exercise one. */
    char db[128];
    g_snprintf(db,sizeof(db),
               i18n_tr("%s   %.0f dB   %ld frames   %ld ksym%s\n(Show HFDL for the message panel)"),
               "sig",-42.0,(glong)7,(glong)123,"");
    if(strstr(db,"(Откройте HFDL для панели сообщений)")==NULL) return 51;
    if(strstr(db,"-42 dB")==NULL || strstr(db,"7 frames")==NULL) return 52;
  }
  if(strcmp(i18n_tr("Status: %s"),"Статус: %s")!=0) return 46;
  if(strcmp(i18n_tr("stopped"),"остановлен")!=0) return 47;
  if(strcmp(i18n_tr("Correction: %+.2f ppm    Reference: %s"),
            "Коррекция: %+.2f ppm    Опорная: %s")!=0) return 48;
  {
    char st[128];
    g_snprintf(st,sizeof(st),i18n_tr("listening on :%d (clients: %d%s%s)"),
               40001,0,"","");
    if(strcmp(st,"прослушивание на :40001 (клиентов: 0)")!=0) return 49;
  }
  if(strcmp(i18n_tr("ASSIGNED TX"),"НАЗНАЧЕН TX")!=0) return 37;
  if(strcmp(i18n_tr("Tuning"),"Настройка")!=0) return 29;
  if(strcmp(i18n_tr("Zoom in"),"Увеличить масштаб")!=0) return 30;
  if(strcmp(i18n_tr("Event"),"Событие")!=0) return 31;
  if(strcmp(i18n_tr("Bundled components"),"Встроенные компоненты")!=0) return 32;
  if(strcmp(i18n_tr("Narrow-band, 10489.500–10490.000 MHz (SSB/CW/digi)"),
            "Узкополосный, 10489,500–10490,000 MHz (SSB/CW/digi)")!=0)
    return 36;
  if(strcmp(i18n_tr("This device does not support diversity reception (it needs Protocol 1 or Protocol 2, two receivers and two ADCs), so it cannot be enabled here."),
            "Это устройство не поддерживает Diversity: нужны Protocol 1 или Protocol 2, два приёмника и два ADC. Поэтому включить его здесь нельзя.")!=0)
    return 33;
  if(strcmp(i18n_tr("Active device rate: %s. Maximum receiver span: %s."),
            "Активная частота устройства: %s. Максимальная полоса приёмника: %s.")!=0)
    return 26;
  char rate_status[256];
  g_snprintf(rate_status,sizeof(rate_status),
             i18n_tr("Active device rate: %s. Maximum receiver span: %s."),
             "768k","384k");
  if(strcmp(rate_status,
            "Активная частота устройства: 768k. Максимальная полоса приёмника: 384k.")!=0)
    return 27;
  if(strcmp(i18n_tr("VFO"),"VFO")!=0) return 3; /* technical term */
  if(strcmp(i18n_tr("AGC"),"AGC")!=0) return 13; /* technical term */

  /* Re-initialization proves that the independent global preference survives
   * without relying on any particular radio's .props file. */
  i18n_init(dir);
  if(i18n_language()!=I18N_RU) return 4;
  i18n_set_language(I18N_UK);
  if(strcmp(i18n_tr("Save"),"Зберегти")!=0) return 5;
  if(strcmp(i18n_tr("Close this receiver"),"Закрити цей приймач")!=0) return 14;
  if(strcmp(i18n_tr("Microphone Gain"),"Підсилення мікрофона")!=0) return 21;
  if(strcmp(i18n_tr("Transmit"),"Передавання")!=0) return 34;
  i18n_set_language(I18N_BE);
  if(strcmp(i18n_tr("No settings found"),"Налады не знойдзены")!=0) return 6;
  if(strcmp(i18n_tr("MIDI Device"),"Прылада MIDI")!=0) return 15;
  if(strcmp(i18n_tr("Drive"),"Магутнасць TX")!=0) return 22;
  if(strcmp(i18n_tr("Filter"),"Фільтр")!=0) return 35;
  i18n_set_language(I18N_EN);
  if(strcmp(i18n_tr("Save"),"Save")!=0) return 7;

  char *path=g_build_filename(dir,"language",NULL);
  g_remove(path);
  g_rmdir(dir);
  g_free(path);
  g_free(dir);
  puts("i18n: all checks passed");
  return 0;
}
