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

#include "config.h"

#include <string.h>
#include <glib/gi18n.h>
#ifdef HAVE_LIBUSB
#include <libusb.h>
#endif

#include "remmina_usb_picker.h"
#include "remmina/remmina_trace_calls.h"

#ifdef HAVE_LIBUSB

typedef struct {
	RemminaUsbPickerDevice dev;
	gchar *label;
	gchar *name;
	gchar *serial;
	gchar *tooltip;
	gboolean selectable;
} PickerDevice;

typedef struct {
	GtkWidget *entry;
	GtkWidget *button;
	GtkWidget *edit_button;
	GtkWidget *menu;
	GtkWidget *note;
	GtkWidget *auto_item;
	GPtrArray *devices;
	gchar *current_value;
	gchar *load_error;
	gboolean load_permission_denied;
	gboolean load_has_smartcard;
	gboolean had_auto;
	gboolean auto_selected;
	gboolean initialized;
	gboolean loading;
	gboolean destroyed;
	gboolean syncing;
	gint ref_count;
} PickerWidget;

typedef struct {
	PickerWidget *state;
	GPtrArray *devices;
	GHashTable *checked_keys;
	gchar *current_value;
	gchar *error_message;
	gboolean permission_denied;
	gboolean has_smartcard;
} PickerLoad;

gchar *remmina_usb_picker_build_redirect_string(const RemminaUsbPickerDevice *devices, gsize n_devices)
{
	TRACE_CALL(__func__);
	GString *ids = g_string_new(NULL);
	GString *addrs = g_string_new(NULL);
	GString *result;
	gboolean first_id = TRUE;
	gboolean first_addr = TRUE;

	if (!devices || n_devices == 0) {
		g_string_free(ids, TRUE);
		g_string_free(addrs, TRUE);
		return g_strdup("");
	}

	for (gsize i = 0; i < n_devices; i++) {
		if (!devices[i].selected)
			continue;
		/* "id:" matches every device with the same VID:PID, so a device that
		 * shares its IDs with another connected device must be redirected by
		 * bus address instead. FreeRDP accepts both groups in one argument. */
		gboolean duplicated = FALSE;
		for (gsize j = 0; j < n_devices; j++) {
			if (i != j && devices[j].vid == devices[i].vid &&
			    devices[j].pid == devices[i].pid) {
				duplicated = TRUE;
				break;
			}
		}
		if (duplicated) {
			if (!first_addr)
				g_string_append_c(addrs, '#');
			g_string_append_printf(addrs, "%02x:%02x",
					       (guint)devices[i].bus, (guint)devices[i].addr);
			first_addr = FALSE;
		} else {
			if (!first_id)
				g_string_append_c(ids, '#');
			g_string_append_printf(ids, "%04x:%04x",
					       (guint)devices[i].vid, (guint)devices[i].pid);
			first_id = FALSE;
		}
	}

	if (ids->len == 0 && addrs->len == 0) {
		g_string_free(ids, TRUE);
		g_string_free(addrs, TRUE);
		return g_strdup("");
	}

	result = g_string_new(NULL);
	if (ids->len > 0) {
		g_string_append(result, "id:");
		g_string_append_len(result, ids->str, ids->len);
	}
	if (addrs->len > 0) {
		if (result->len > 0)
			g_string_append_c(result, ',');
		g_string_append(result, "addr:");
		g_string_append_len(result, addrs->str, addrs->len);
	}
	g_string_free(ids, TRUE);
	g_string_free(addrs, TRUE);
	return g_string_free(result, FALSE);
}

static gboolean picker_parse_hex_pair(const gchar *text, guint max, guint *first, guint *second)
{
	gchar *end = NULL;
	guint64 a = g_ascii_strtoull(text, &end, 16);
	if (end == text || *end != ':')
		return FALSE;
	const gchar *second_text = end + 1;
	guint64 b = g_ascii_strtoull(second_text, &end, 16);
	if (end == second_text || *end != '\0' || a > max || b > max)
		return FALSE;
	*first = (guint)a;
	*second = (guint)b;
	return TRUE;
}

static gboolean picker_token_selects_device(const gchar *token, const RemminaUsbPickerDevice *device)
{
	const gchar *list = NULL;
	gboolean by_addr = FALSE;

	if (g_ascii_strncasecmp(token, "id:", 3) == 0) {
		list = token + 3;
	} else if (g_ascii_strncasecmp(token, "addr:", 5) == 0) {
		list = token + 5;
		by_addr = TRUE;
	} else {
		return FALSE;
	}

	gchar **pairs = g_strsplit(list, "#", -1);
	gboolean matched = FALSE;
	for (guint i = 0; pairs[i] != NULL && !matched; i++) {
		guint first, second;
		if (!picker_parse_hex_pair(pairs[i], by_addr ? G_MAXUINT8 : G_MAXUINT16, &first, &second))
			continue;
		if (by_addr)
			matched = (first == device->bus && second == device->addr);
		else
			matched = (first == device->vid && second == device->pid);
	}
	g_strfreev(pairs);
	return matched;
}

static gboolean picker_existing_selects_device(const gchar *value, const RemminaUsbPickerDevice *device)
{
	if (!value || value[0] == '\0')
		return FALSE;
	gchar **tokens = g_strsplit(value, ",", -1);
	gboolean matched = FALSE;
	for (guint i = 0; tokens[i] != NULL && !matched; i++)
		matched = picker_token_selects_device(tokens[i], device);
	g_strfreev(tokens);
	return matched;
}

static gboolean picker_existing_has_auto(const gchar *value)
{
	if (!value || value[0] == '\0')
		return FALSE;
	gchar **tokens = g_strsplit(value, ",", -1);
	gboolean found = FALSE;
	for (guint i = 0; tokens[i] != NULL && !found; i++)
		found = g_strcmp0(tokens[i], "auto") == 0;
	g_strfreev(tokens);
	return found;
}

/* "dbg" is a FreeRDP urbdrc flag the picker does not manage; keep it so
 * changing devices never silently drops the user's manual options. */
static gboolean picker_existing_has_dbg(const gchar *value)
{
	if (!value || value[0] == '\0')
		return FALSE;
	gchar **tokens = g_strsplit(value, ",", -1);
	gboolean found = FALSE;
	for (guint i = 0; tokens[i] != NULL && !found; i++)
		found = g_strcmp0(tokens[i], "dbg") == 0;
	g_strfreev(tokens);
	return found;
}

static gboolean picker_class_blocked(guint8 cls)
{
	return cls == 0x01 || cls == 0x03 || cls == 0x09;
}

static const gchar *picker_class_name(guint8 cls)
{
	switch (cls) {
	case 0x00:
		return _("Composite device");
	case 0x01:
		return _("Audio");
	case 0x02:
		return _("Communications");
	case 0x03:
		return _("Human interface device (HID)");
	case 0x05:
		return _("Physical");
	case 0x06:
		return _("Image");
	case 0x07:
		return _("Printer");
	case 0x08:
		return _("Mass storage");
	case 0x09:
		return _("Hub");
	case 0x0a:
		return _("CDC data");
	case 0x0b:
		return _("Smart card");
	case 0x0e:
		return _("Video");
	case 0xe0:
		return _("Wireless controller");
	case 0xff:
		return _("Vendor specific");
	default:
		return _("Unknown");
	}
}

static const gchar *picker_blocked_reason(guint8 cls)
{
	switch (cls) {
	case 0x01:
		return _("Audio-class USB devices are blocked from redirection by Windows Server policy.");
	case 0x03:
		return _("HID devices such as keyboards and mice are blocked from redirection by Windows Server policy.");
	case 0x09:
		return _("USB hubs are blocked from redirection by Windows Server policy.");
	default:
		return NULL;
	}
}

static const gchar *picker_class_tooltip(guint8 cls)
{
	if (cls == 0x08)
		return _("Mass storage devices may be blocked by Windows Server policy. Use Shared Folder if the device does not appear.");
	return picker_blocked_reason(cls);
}

static gchar *picker_read_string(libusb_device_handle *handle, guint8 index)
{
	unsigned char buffer[256];

	if (index == 0)
		return NULL;
	int length = libusb_get_string_descriptor_ascii(handle, index, buffer, sizeof(buffer));
	if (length <= 0)
		return NULL;
	return g_strndup((const gchar *)buffer, (gsize)length);
}

static gboolean picker_text_is_security_key(const gchar *text)
{
	static const gchar *needles[] = {
		"fido", "u2f", "security key", "yubikey", "yubico",
		"nitrokey", "solo key", "onlykey", "smart card", NULL
	};

	if (!text)
		return FALSE;
	gchar *lower = g_ascii_strdown(text, -1);
	gboolean found = FALSE;
	for (guint i = 0; needles[i] != NULL && !found; i++) {
		if (strstr(lower, needles[i]) != NULL)
			found = TRUE;
	}
	g_free(lower);
	return found;
}

static guint8 picker_effective_class(const struct libusb_device_descriptor *desc,
				     const struct libusb_config_descriptor *config,
				     gboolean *has_hid, gboolean *has_smartcard)
{
	guint8 effective = desc->bDeviceClass;
	*has_hid = (effective == 0x03);
	*has_smartcard = (effective == 0x0b);

	if (!config)
		return effective;

	for (unsigned int i = 0; i < config->bNumInterfaces; i++) {
		const struct libusb_interface *iface = &config->interface[i];
		for (int a = 0; a < iface->num_altsetting; a++) {
			guint8 cls = iface->altsetting[a].bInterfaceClass;
			if (cls == 0x03)
				*has_hid = TRUE;
			if (cls == 0x0b)
				*has_smartcard = TRUE;
			if (!picker_class_blocked(effective) && picker_class_blocked(cls))
				effective = cls;
			else if (effective == 0x00 && cls != 0x00)
				effective = cls;
		}
	}

	return effective;
}

static void picker_device_free(gpointer data)
{
	PickerDevice *device = data;
	g_free(device->label);
	g_free(device->name);
	g_free(device->serial);
	g_free(device->tooltip);
	g_free(device);
}

static void picker_enumerate(GPtrArray *devices, GHashTable *checked_keys,
			     const gchar *current_value, gchar **error_message,
			     gboolean *permission_denied, gboolean *has_smartcard)
{
	libusb_context *context = NULL;
	libusb_device **list = NULL;

	*error_message = NULL;
	*permission_denied = FALSE;
	*has_smartcard = FALSE;

	int rc = libusb_init(&context);
	if (rc < 0) {
		*error_message = g_strdup_printf(_("Could not initialize USB support: %s"),
						 libusb_error_name(rc));
		return;
	}

	ssize_t count = libusb_get_device_list(context, &list);
	if (count < 0) {
		if (count == LIBUSB_ERROR_ACCESS)
			*error_message = g_strdup(_("Cannot access USB devices. A udev rule is needed to give your user permission to use USB devices. After fixing permissions, reopen this menu to scan again."));
		else
			*error_message = g_strdup_printf(_("Could not list USB devices: %s"),
							 libusb_error_name((int)count));
		libusb_exit(context);
		return;
	}

	for (ssize_t i = 0; i < count; i++) {
		libusb_device *device = list[i];
		struct libusb_device_descriptor desc;
		if (libusb_get_device_descriptor(device, &desc) != 0)
			continue;

		gchar *product = NULL;
		gchar *manufacturer = NULL;
		gchar *serial = NULL;
		libusb_device_handle *handle = NULL;
		int open_rc = libusb_open(device, &handle);
		if (open_rc == 0) {
			product = picker_read_string(handle, desc.iProduct);
			manufacturer = picker_read_string(handle, desc.iManufacturer);
			serial = picker_read_string(handle, desc.iSerialNumber);
			libusb_close(handle);
		} else if (open_rc == LIBUSB_ERROR_ACCESS) {
			*permission_denied = TRUE;
		}

		struct libusb_config_descriptor *config = NULL;
		libusb_get_config_descriptor(device, 0, &config);
		gboolean has_hid = FALSE;
		gboolean has_smartcard_class = FALSE;
		guint8 effective_class = picker_effective_class(&desc, config, &has_hid,
								&has_smartcard_class);
		if (config)
			libusb_free_config_descriptor(config);

		/* Smart card readers and FIDO/security keys belong to "Share a
		 * smart card", not to the urbdrc channel. String matching is a
		 * heuristic for HID security keys, which have no distinct class. */
		if (has_smartcard_class ||
		    (has_hid && (picker_text_is_security_key(product) ||
				 picker_text_is_security_key(manufacturer)))) {
			*has_smartcard = TRUE;
			g_free(product);
			g_free(manufacturer);
			g_free(serial);
			continue;
		}

		PickerDevice *entry = g_new0(PickerDevice, 1);
		entry->dev.vid = desc.idVendor;
		entry->dev.pid = desc.idProduct;
		entry->dev.bus = libusb_get_bus_number(device);
		entry->dev.addr = libusb_get_device_address(device);
		entry->selectable = !picker_class_blocked(effective_class);

		const gchar *product_name = (product && product[0] != '\0') ? product : _("Unknown device");
		entry->name = g_strdup(product_name);
		entry->serial = serial;
		entry->label = g_strdup_printf(_("%s (%04x:%04x) — %s (0x%02x)"),
					       product_name,
					       (guint)entry->dev.vid,
					       (guint)entry->dev.pid,
					       picker_class_name(effective_class),
					       (guint)effective_class);
		if (!entry->selectable || effective_class == 0x08)
			entry->tooltip = g_strdup(picker_class_tooltip(effective_class));
		g_free(product);
		g_free(manufacturer);

		if (entry->selectable) {
			gchar *key = g_strdup_printf("%04x:%04x:%02x:%02x",
						     (guint)entry->dev.vid,
						     (guint)entry->dev.pid,
						     (guint)entry->dev.bus,
						     (guint)entry->dev.addr);
			if (checked_keys)
				entry->dev.selected = g_hash_table_contains(checked_keys, key);
			else
				entry->dev.selected = picker_existing_selects_device(current_value,
										     &entry->dev);
			g_free(key);
		}

		g_ptr_array_add(devices, entry);
	}

	/* Append serial or bus:addr to devices sharing a VID:PID so duplicate
	 * product names remain distinguishable in the menu. */
	for (guint i = 0; i < devices->len; i++) {
		PickerDevice *device = g_ptr_array_index(devices, i);
		guint duplicates = 0;
		for (guint j = 0; j < devices->len; j++) {
			PickerDevice *other = g_ptr_array_index(devices, j);
			if (device->dev.vid == other->dev.vid && device->dev.pid == other->dev.pid)
				duplicates++;
		}
		if (duplicates < 2)
			continue;
		gchar *suffix;
		if (device->serial && device->serial[0] != '\0')
			suffix = g_strdup_printf(" [%s]", device->serial);
		else
			suffix = g_strdup_printf(" (%02x:%02x)", (guint)device->dev.bus,
						 (guint)device->dev.addr);
		gchar *new_label = g_strconcat(device->label, suffix, NULL);
		gchar *new_name = g_strconcat(device->name, suffix, NULL);
		g_free(device->label);
		g_free(device->name);
		g_free(suffix);
		device->label = new_label;
		device->name = new_name;
	}

	libusb_free_device_list(list, 1);
	libusb_exit(context);
}

static guint picker_selected_count(PickerWidget *state)
{
	guint n = 0;
	for (guint i = 0; i < state->devices->len; i++) {
		PickerDevice *device = g_ptr_array_index(state->devices, i);
		if (device->selectable && device->dev.selected)
			n++;
	}
	return n;
}

static void picker_update_label(PickerWidget *state)
{
	guint count = picker_selected_count(state);
	GString *label = g_string_new(NULL);

	if (state->auto_selected) {
		g_string_append(label, _("auto"));
	} else if (count == 0) {
		const gchar *entry_text = gtk_entry_get_text(GTK_ENTRY(state->entry));
		if (entry_text && entry_text[0] != '\0')
			g_string_append(label, entry_text);
		else
			g_string_append(label, _("Select USB devices..."));
	} else if (count > 3) {
		g_string_append_printf(label, _("%u devices selected"), count);
	} else {
		guint added = 0;
		for (guint i = 0; i < state->devices->len; i++) {
			PickerDevice *device = g_ptr_array_index(state->devices, i);
			if (!device->selectable || !device->dev.selected)
				continue;
			if (added++ > 0)
				g_string_append(label, ", ");
			g_string_append(label, device->name);
		}
	}

	gtk_button_set_label(GTK_BUTTON(state->button), label->str);
	g_string_free(label, TRUE);
	gtk_widget_set_visible(state->note,
			       state->had_auto && !state->auto_selected && count > 0);
}

static void picker_apply_selection(PickerWidget *state)
{
	guint count = picker_selected_count(state);
	gchar *managed = NULL;
	gchar *value;
	gboolean keep_dbg;

	if (state->auto_selected) {
		managed = g_strdup("auto");
	} else if (count == 0) {
		managed = g_strdup("");
	} else {
		RemminaUsbPickerDevice *flat = g_new0(RemminaUsbPickerDevice, state->devices->len);
		guint n = 0;
		for (guint i = 0; i < state->devices->len; i++) {
			PickerDevice *device = g_ptr_array_index(state->devices, i);
			if (device->selectable)
				flat[n++] = device->dev;
		}
		managed = remmina_usb_picker_build_redirect_string(flat, n);
		g_free(flat);
	}

	keep_dbg = picker_existing_has_dbg(gtk_entry_get_text(GTK_ENTRY(state->entry)));
	if (keep_dbg && managed[0] != '\0')
		value = g_strdup_printf("dbg,%s", managed);
	else if (keep_dbg)
		value = g_strdup("dbg");
	else
		value = g_strdup(managed);
	g_free(managed);

	if (g_strcmp0(gtk_entry_get_text(GTK_ENTRY(state->entry)), value) != 0)
		gtk_entry_set_text(GTK_ENTRY(state->entry), value);
	/* The entry text is the authoritative value for the current state: a
	 * later refresh re-checks devices from it if a scan result is lost. */
	g_free(state->current_value);
	state->current_value = g_strdup(value);
	g_free(value);
	picker_update_label(state);
}

static void picker_sync_menu_state(PickerWidget *state)
{
	state->syncing = TRUE;
	GList *children = gtk_container_get_children(GTK_CONTAINER(state->menu));
	for (GList *l = children; l != NULL; l = l->next) {
		GtkWidget *item = GTK_WIDGET(l->data);
		if (!GTK_IS_CHECK_MENU_ITEM(item))
			continue;
		if (item == state->auto_item) {
			gtk_check_menu_item_set_active(GTK_CHECK_MENU_ITEM(item), state->auto_selected);
			continue;
		}
		PickerDevice *device = g_object_get_data(G_OBJECT(item), "usb-device");
		if (device)
			gtk_check_menu_item_set_active(GTK_CHECK_MENU_ITEM(item),
						       device->dev.selected && !state->auto_selected);
	}
	g_list_free(children);
	state->syncing = FALSE;
}

static void picker_device_toggled_cb(GtkCheckMenuItem *item, PickerWidget *state)
{
	if (state->syncing)
		return;
	PickerDevice *device = g_object_get_data(G_OBJECT(item), "usb-device");
	if (!device || !device->selectable)
		return;
	gboolean active = gtk_check_menu_item_get_active(item);
	if (active && state->auto_selected) {
		state->auto_selected = FALSE;
		state->syncing = TRUE;
		if (state->auto_item)
			gtk_check_menu_item_set_active(GTK_CHECK_MENU_ITEM(state->auto_item), FALSE);
		state->syncing = FALSE;
	}
	device->dev.selected = active;
	picker_apply_selection(state);
}

static void picker_auto_toggled_cb(GtkCheckMenuItem *item, PickerWidget *state)
{
	if (state->syncing)
		return;
	gboolean active = gtk_check_menu_item_get_active(item);
	if (active == state->auto_selected)
		return;
	state->auto_selected = active;
	if (active) {
		for (guint i = 0; i < state->devices->len; i++) {
			PickerDevice *device = g_ptr_array_index(state->devices, i);
			device->dev.selected = FALSE;
		}
	}
	picker_sync_menu_state(state);
	picker_apply_selection(state);
}

static void picker_clear_selection_cb(GtkMenuItem *item, PickerWidget *state)
{
	(void)item;
	state->auto_selected = FALSE;
	for (guint i = 0; i < state->devices->len; i++) {
		PickerDevice *device = g_ptr_array_index(state->devices, i);
		device->dev.selected = FALSE;
	}
	picker_sync_menu_state(state);
	picker_apply_selection(state);
}

static void picker_add_info_item(PickerWidget *state, const gchar *text)
{
	GtkWidget *item = gtk_menu_item_new_with_label(text);
	gtk_widget_set_sensitive(item, FALSE);
	gtk_menu_shell_append(GTK_MENU_SHELL(state->menu), item);
	gtk_widget_show(item);
}

static void picker_clear_menu(PickerWidget *state)
{
	state->auto_item = NULL;
	GList *children = gtk_container_get_children(GTK_CONTAINER(state->menu));
	for (GList *l = children; l != NULL; l = l->next)
		gtk_widget_destroy(GTK_WIDGET(l->data));
	g_list_free(children);
}

static void picker_populate_menu(PickerWidget *state, const gchar *error_message,
				 gboolean permission_denied, gboolean has_smartcard,
				 gboolean loading)
{
	state->syncing = TRUE;
	picker_clear_menu(state);

	if (error_message)
		picker_add_info_item(state, error_message);
	else if (permission_denied)
		picker_add_info_item(state, _("Cannot access USB devices. A udev rule is needed to give your user permission to use USB devices. After fixing permissions, reopen this menu to scan again."));

	if (has_smartcard)
		picker_add_info_item(state, _("Smart card readers and security keys are not listed here. Use “Share a smart card” instead."));

	state->auto_item = gtk_check_menu_item_new_with_label(_("All USB devices (auto)"));
	gtk_widget_set_tooltip_text(state->auto_item, _("Redirect every USB device that can be redirected, including devices connected later."));
	gtk_check_menu_item_set_active(GTK_CHECK_MENU_ITEM(state->auto_item), state->auto_selected);
	g_signal_connect(state->auto_item, "toggled", G_CALLBACK(picker_auto_toggled_cb), state);
	gtk_menu_shell_append(GTK_MENU_SHELL(state->menu), state->auto_item);
	gtk_widget_show(state->auto_item);

	GtkWidget *clear_item = gtk_menu_item_new_with_label(_("Clear selection"));
	g_signal_connect(clear_item, "activate", G_CALLBACK(picker_clear_selection_cb), state);
	gtk_menu_shell_append(GTK_MENU_SHELL(state->menu), clear_item);
	gtk_widget_show(clear_item);

	const gchar *entry_text = gtk_entry_get_text(GTK_ENTRY(state->entry));
	if (!error_message && !state->auto_selected && entry_text && entry_text[0] != '\0' &&
	    picker_selected_count(state) == 0) {
		gchar *manual = g_strdup_printf(_("Manual value: %s"), entry_text);
		picker_add_info_item(state, manual);
		g_free(manual);
	}

	if (state->devices->len > 0) {
		GtkWidget *separator = gtk_separator_menu_item_new();
		gtk_menu_shell_append(GTK_MENU_SHELL(state->menu), separator);
		gtk_widget_show(separator);
		picker_add_info_item(state, _("Checked devices are redirected to the remote session:"));
	}

	for (guint i = 0; i < state->devices->len; i++) {
		PickerDevice *device = g_ptr_array_index(state->devices, i);
		GtkWidget *item = gtk_check_menu_item_new_with_label(device->label);
		gtk_check_menu_item_set_active(GTK_CHECK_MENU_ITEM(item),
					       device->dev.selected && device->selectable &&
					       !state->auto_selected);
		gtk_widget_set_sensitive(item, device->selectable);
		if (device->tooltip)
			gtk_widget_set_tooltip_text(item, device->tooltip);
		g_object_set_data(G_OBJECT(item), "usb-device", device);
		g_signal_connect(item, "toggled", G_CALLBACK(picker_device_toggled_cb), state);
		gtk_menu_shell_append(GTK_MENU_SHELL(state->menu), item);
		gtk_widget_show(item);
	}

	if (loading)
		picker_add_info_item(state, _("Scanning USB devices..."));
	else if (!error_message && state->devices->len == 0 && !permission_denied && !has_smartcard)
		picker_add_info_item(state, _("No USB devices found. Connect a device, then reopen this menu to scan again."));

	state->syncing = FALSE;
}

static PickerWidget *picker_state_ref(PickerWidget *state)
{
	g_atomic_int_inc(&state->ref_count);
	return state;
}

static void picker_state_unref(PickerWidget *state)
{
	if (g_atomic_int_dec_and_test(&state->ref_count)) {
		g_ptr_array_free(state->devices, TRUE);
		g_free(state->current_value);
		g_free(state->load_error);
		g_free(state);
	}
}

static void picker_box_destroyed(gpointer data)
{
	PickerWidget *state = data;
	state->destroyed = TRUE;
	/* The hidden entry is not parented to any container: the file editor
	 * keeps a raw pointer to it for saving the profile value. Own and
	 * destroy it here so it does not leak when the editor is closed. */
	if (state->entry) {
		g_object_ref_sink(state->entry);
		gtk_widget_destroy(state->entry);
		g_object_unref(state->entry);
		state->entry = NULL;
	}
	picker_state_unref(state);
}

static gboolean picker_load_done_idle(gpointer user_data)
{
	PickerLoad *load = user_data;
	PickerWidget *state = load->state;
	if (!state->destroyed) {
		state->loading = FALSE;
		/* GtkMenu does not resize children added after it is mapped, so only
		 * apply a finished scan to a menu that is not currently open. The
		 * next show rebuilds the menu from these cached results. */
		if (!gtk_widget_get_mapped(state->menu)) {
			GPtrArray *old_devices = state->devices;
			state->devices = load->devices;
			load->devices = old_devices;
			g_free(state->load_error);
			state->load_error = g_strdup(load->error_message);
			state->load_permission_denied = load->permission_denied;
			state->load_has_smartcard = load->has_smartcard;
			/* A failed scan leaves an empty device list; force the next
			 * successful scan to re-check devices from the saved value
			 * instead of the now-empty checked-key set. */
			state->initialized = (load->error_message == NULL);
			picker_populate_menu(state, state->load_error,
					     state->load_permission_denied,
					     state->load_has_smartcard, FALSE);
		}
		picker_update_label(state);
	}
	if (load->devices)
		g_ptr_array_free(load->devices, TRUE);
	if (load->checked_keys)
		g_hash_table_destroy(load->checked_keys);
	g_free(load->current_value);
	g_free(load->error_message);
	picker_state_unref(state);
	g_free(load);
	return G_SOURCE_REMOVE;
}

static gpointer picker_load_thread(gpointer user_data)
{
	PickerLoad *load = user_data;
	load->devices = g_ptr_array_new_with_free_func(picker_device_free);
	picker_enumerate(load->devices, load->checked_keys, load->current_value,
			 &load->error_message, &load->permission_denied, &load->has_smartcard);
	if (load->checked_keys) {
		g_hash_table_destroy(load->checked_keys);
		load->checked_keys = NULL;
	}
	g_idle_add(picker_load_done_idle, load);
	return NULL;
}

static void picker_start_refresh(PickerWidget *state)
{
	if (state->loading || state->destroyed)
		return;
	state->loading = TRUE;
	gtk_button_set_label(GTK_BUTTON(state->button), _("Scanning USB devices..."));

	PickerLoad *load = g_new0(PickerLoad, 1);
	load->state = picker_state_ref(state);
	load->current_value = g_strdup(state->current_value);
	if (state->initialized) {
		load->checked_keys = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
		for (guint i = 0; i < state->devices->len; i++) {
			PickerDevice *device = g_ptr_array_index(state->devices, i);
			if (device->selectable && device->dev.selected) {
				gchar *key = g_strdup_printf("%04x:%04x:%02x:%02x",
							     (guint)device->dev.vid,
							     (guint)device->dev.pid,
							     (guint)device->dev.bus,
							     (guint)device->dev.addr);
				g_hash_table_add(load->checked_keys, key);
			}
		}
	}
	GThread *thread = g_thread_new("usb-scan", picker_load_thread, load);
	g_thread_unref(thread);
}

static void picker_menu_show_cb(GtkWidget *menu, PickerWidget *state)
{
	(void)menu;
	/* Rebuild from the last scan *before* the menu is mapped: GtkMenu does not
	 * grow to fit items added while it is already open. The refresh started
	 * below updates the cached list shown the next time the menu opens. */
	picker_populate_menu(state, state->load_error, state->load_permission_denied,
			     state->load_has_smartcard, state->loading);
	picker_start_refresh(state);
}

static void picker_manual_dialog_destroyed_cb(GtkWidget *widget, gboolean *destroyed)
{
	(void)widget;
	*destroyed = TRUE;
}

static gboolean picker_edit_manual_dialog(PickerWidget *state)
{
	/* The hidden entry is never parented, so its toplevel is itself; use the
	 * selector button to reach the editor window and keep the dialog modal
	 * to it. */
	GtkWidget *toplevel = gtk_widget_get_toplevel(state->button);
	GtkWindow *parent = (toplevel && GTK_IS_WINDOW(toplevel)) ? GTK_WINDOW(toplevel) : NULL;
	GtkWidget *dialog = gtk_dialog_new_with_buttons(_("Edit USB redirection value"), parent,
							GTK_DIALOG_MODAL | GTK_DIALOG_DESTROY_WITH_PARENT,
							_("_Cancel"), GTK_RESPONSE_CANCEL,
							_("_OK"), GTK_RESPONSE_OK, NULL);
	gtk_window_set_default_size(GTK_WINDOW(dialog), 420, -1);
	GtkWidget *content = gtk_dialog_get_content_area(GTK_DIALOG(dialog));
	GtkWidget *box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
	gtk_container_set_border_width(GTK_CONTAINER(box), 12);
	GtkWidget *label = gtk_label_new_with_mnemonic(_("_USB redirection string"));
	gtk_widget_set_halign(label, GTK_ALIGN_START);
	GtkWidget *entry = gtk_entry_new();
	gtk_entry_set_placeholder_text(GTK_ENTRY(entry), _("e.g. auto or id:054c:0268"));
	gtk_label_set_mnemonic_widget(GTK_LABEL(label), entry);
	gtk_entry_set_text(GTK_ENTRY(entry), gtk_entry_get_text(GTK_ENTRY(state->entry)));
	gtk_entry_set_activates_default(GTK_ENTRY(entry), TRUE);
	gtk_dialog_set_default_response(GTK_DIALOG(dialog), GTK_RESPONSE_OK);
	gtk_box_pack_start(GTK_BOX(box), label, FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(box), entry, FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(content), box, TRUE, TRUE, 0);
	gtk_widget_show_all(dialog);

	gboolean changed = FALSE;
	/* Hold a reference to state and a weak pointer to dialog: if the parent
	 * window is destroyed while gtk_dialog_run() is active, the dialog (and
	 * possibly the selector) can be destroyed before it returns. */
	picker_state_ref(state);
	gboolean dialog_destroyed = FALSE;
	GtkWidget *dialog_ptr = dialog;
	g_object_add_weak_pointer(G_OBJECT(dialog), (gpointer *)&dialog_ptr);
	g_signal_connect(dialog, "destroy", G_CALLBACK(picker_manual_dialog_destroyed_cb),
			 &dialog_destroyed);
	gint response = gtk_dialog_run(GTK_DIALOG(dialog));
	if (!dialog_destroyed && dialog_ptr != NULL) {
		g_object_remove_weak_pointer(G_OBJECT(dialog), (gpointer *)&dialog_ptr);
		if (response == GTK_RESPONSE_OK && !state->destroyed) {
			g_free(state->current_value);
			state->current_value = g_strdup(gtk_entry_get_text(GTK_ENTRY(entry)));
			state->auto_selected = picker_existing_has_auto(state->current_value);
			state->had_auto = state->auto_selected;
			state->initialized = FALSE;
			for (guint i = 0; i < state->devices->len; i++) {
				PickerDevice *device = g_ptr_array_index(state->devices, i);
				device->dev.selected = FALSE;
			}
			if (g_strcmp0(gtk_entry_get_text(GTK_ENTRY(state->entry)), state->current_value) != 0)
				gtk_entry_set_text(GTK_ENTRY(state->entry), state->current_value);
			picker_update_label(state);
			changed = TRUE;
		}
		gtk_widget_destroy(dialog);
	}
	picker_state_unref(state);
	return changed;
}

static void picker_edit_manual_cb(GtkButton *button, PickerWidget *state)
{
	(void)button;
	picker_edit_manual_dialog(state);
}

GtkWidget *remmina_usb_picker_create_selector(const gchar *current_value, const gchar *tooltip,
					      GtkWidget **entry_out)
{
	TRACE_CALL(__func__);
	PickerWidget *state = g_new0(PickerWidget, 1);
	GtkWidget *box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);

	state->ref_count = 1;
	state->current_value = g_strdup(current_value ? current_value : "");
	state->had_auto = picker_existing_has_auto(state->current_value);
	state->auto_selected = state->had_auto;
	state->devices = g_ptr_array_new_with_free_func(picker_device_free);

	state->entry = gtk_entry_new();
	gtk_entry_set_text(GTK_ENTRY(state->entry), state->current_value);
	gtk_widget_set_no_show_all(state->entry, TRUE);
	gtk_widget_set_sensitive(state->entry, TRUE);

	state->button = gtk_menu_button_new();
	{
		const gchar *intro = _("Select the USB devices to redirect to the remote session.");
		/* Deliberately untranslated: author credit for the picker. */
		const gchar *credit = "USB picker by Younes Daoudi (@daoudiyounes)";
		gchar *full_tip = (tooltip && tooltip[0] != '\0')
			? g_strdup_printf("%s\n%s\n\n%s", intro, tooltip, credit)
			: g_strdup_printf("%s\n\n%s", intro, credit);
		gtk_widget_set_tooltip_text(state->button, full_tip);
		g_free(full_tip);
	}
	gtk_widget_show(state->button);
	gtk_box_pack_start(GTK_BOX(box), state->button, TRUE, TRUE, 0);

	state->menu = gtk_menu_new();
	g_signal_connect(state->menu, "show", G_CALLBACK(picker_menu_show_cb), state);
	gtk_menu_button_set_popup(GTK_MENU_BUTTON(state->button), state->menu);

	state->edit_button = gtk_button_new_from_icon_name("document-edit-symbolic", GTK_ICON_SIZE_BUTTON);
	gtk_widget_set_tooltip_text(state->edit_button, _("Edit the USB redirection value manually"));
	gtk_widget_show(state->edit_button);
	g_signal_connect(state->edit_button, "clicked", G_CALLBACK(picker_edit_manual_cb), state);
	gtk_box_pack_start(GTK_BOX(box), state->edit_button, FALSE, FALSE, 0);

	state->note = gtk_label_new(_("“auto” will be replaced by the selected devices."));
	gtk_widget_show(state->note);
	gtk_widget_set_visible(state->note, FALSE);
	gtk_box_pack_start(GTK_BOX(box), state->note, FALSE, FALSE, 0);

	g_object_set_data_full(G_OBJECT(box), "usb-picker-state", state, picker_box_destroyed);
	gtk_widget_show(box);

	if (state->auto_selected)
		gtk_button_set_label(GTK_BUTTON(state->button), _("auto"));
	else if (state->current_value[0] == '\0')
		gtk_button_set_label(GTK_BUTTON(state->button), _("Select USB devices..."));
	else
		gtk_button_set_label(GTK_BUTTON(state->button), state->current_value);

	if (entry_out)
		*entry_out = state->entry;

	/* Prime the cached device list so the first open of the menu shows
	 * results; refreshes triggered by later opens are applied on reopen. */
	picker_start_refresh(state);
	return box;
}

#else /* !HAVE_LIBUSB */

gchar *remmina_usb_picker_build_redirect_string(const RemminaUsbPickerDevice *devices, gsize n_devices)
{
	TRACE_CALL(__func__);
	(void)devices;
	(void)n_devices;
	return g_strdup("");
}

GtkWidget *remmina_usb_picker_create_selector(const gchar *current_value, const gchar *tooltip,
					      GtkWidget **entry_out)
{
	TRACE_CALL(__func__);
	GtkWidget *entry = gtk_entry_new();
	/* Widgets are created hidden: the editor only attaches this entry to its
	 * grid, so it must be shown here to remain editable without libusb. */
	gtk_widget_show(entry);
	if (current_value)
		gtk_entry_set_text(GTK_ENTRY(entry), current_value);
	if (tooltip)
		gtk_widget_set_tooltip_text(entry, tooltip);
	if (entry_out)
		*entry_out = entry;
	return entry;
}

#endif /* HAVE_LIBUSB */
