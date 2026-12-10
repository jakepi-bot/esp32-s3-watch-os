#pragma once

/* The peripheral side of the watch: the services a phone expects to find on an
 * accessory. Nothing in the ANCS flow needs these - ANCS runs the other way, with
 * the phone as server - but iOS only treats a peripheral as an accessory worth
 * offering notification sharing to if it has a GATT database with something in it.
 * See the note in svc_gatt.c. */
void wd_gatt_init(void);

/* Describe the registered services for the console: "<dis hdl> <bas hdl> ...". */
int wd_gatt_dump(char *out, size_t cap);

/* Publish the current charge level to any subscribed phone. */
void wd_gatt_battery_update(void);
