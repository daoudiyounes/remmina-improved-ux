/*
 * Remmina - The GTK+ Remote Desktop Client
 * Copyright (C) 2026 Younes Daoudi <younes.daoudi04@gmail.com>
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program; if not, write to the Free Software
 * Foundation, Inc., 51 Franklin Street, Fifth Floor, Boston, MA  02110-1301, USA.
 *
 */

#pragma once

#include <glib.h>
#include <gtk/gtk.h>

G_BEGIN_DECLS

typedef struct {
	guint16 vid;
	guint16 pid;
	guint8 bus;
	guint8 addr;
	gboolean selected;
} RemminaUsbPickerDevice;

/* Pure string builder: emits the urbdrc channel arguments accepted by
 * FreeRDP, e.g. "id:054c:0268#4669:6e6b" or, when some devices must be
 * redirected by address, "id:054c:0268,addr:04:0c#05:01". Each group is a
 * prefix of "id:" or "addr:" followed by `#`-separated hex pairs; groups are
 * comma separated. A device whose VID:PID is shared with another connected
 * device is emitted in the "addr:" group because "id:" would match all of
 * them. Returns an empty string when nothing is selected. */
gchar *remmina_usb_picker_build_redirect_string(const RemminaUsbPickerDevice *devices, gsize n_devices);

/* Creates the USB device drop-down selector for the Advanced tab. The hidden
 * GtkEntry holding the profile value is returned through entry_out; the
 * selector owns it and destroys it when the selector is destroyed, so callers
 * must not parent or destroy it. When built without libusb, a plain GtkEntry
 * is returned both as the selector and through entry_out. */
GtkWidget *remmina_usb_picker_create_selector(const gchar *current_value, const gchar *tooltip,
					      GtkWidget **entry_out);

G_END_DECLS
