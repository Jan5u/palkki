#pragma once

#include <systemd/sd-bus.h>

/*
 * The XDG desktop portal's file chooser (org.freedesktop.portal.FileChooser): the dialog is the
 * desktop's own (GTK, KDE, ...), opened by xdg-desktop-portal on palkki's behalf. Asynchronous:
 * the answer arrives as a Request.Response signal, dispatched with the rest of the bus.
 */
struct portal_chooser {
    sd_bus_slot *response; // the Response match; nullptr when no dialog is open
    sd_bus_slot *call;     // the OpenFile call until it is answered
    void (*done)(void *data, const char *path);
    void *data;
};

/* Opens the dialog for one image, starting in ~/Pictures; done gets the chosen file's path, and
 * is not called when the dialog is cancelled. False if it couldn't be opened, or one already is. */
bool portal_choose_image(struct portal_chooser *c, sd_bus *bus,
                         void (*done)(void *data, const char *path), void *data);

/* Forgets an open dialog (done is never called). */
void portal_chooser_cancel(struct portal_chooser *c);
