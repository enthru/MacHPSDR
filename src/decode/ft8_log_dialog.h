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

#ifndef _FT8_LOG_DIALOG_H
#define _FT8_LOG_DIALOG_H

#include <gtk/gtk.h>
#include "radio.h"

// Build the "QSO Log" configuration page: the QSOs in ft8_log.adi, filtered by
// time and callsign, with a resend of the selected ones to the network logger
// (for a QSO made while the logger was not running).
extern GtkWidget *create_ft8_log_dialog(RADIO *radio);

#endif
