// SPDX-License-Identifier: AGPL-3.0-or-later
/* The goggles' Bluetooth for a speaker: the radio and the firmware's BlueZ daemon (started when
 * they do not run), the search for devices, pairing. The sound itself goes over our own A2DP
 * link (aout.h); the daemon keeps the pairing keys that the link needs. */
#ifndef JF_BT_H
#define JF_BT_H
#include <stddef.h>

typedef struct {
    char address[18];           /* AA:BB:CC:DD:EE:FF */
    char name[64];              /* empty: the device gave none */
    int paired;
    int audio;                  /* it says that it plays sound (an A2DP sink) */
    int rssi;                   /* dBm; 0: not seen in this search */
} bt_device;

/* 1 when the adapter is there and switched on, else 0. */
int bt_on(void);
/* Starts what does not run yet: the driver, the link to the radio, the bus, the daemon; then
 * switches the adapter on. step, when not NULL, gets the name of each stage. 0, or -1 with the
 * reason in err. Takes up to half a minute. */
int bt_start(void (*step)(void *user, const char *what), void *user, char *err, size_t cap);
/* The search for classic Bluetooth devices: 0 or -1. */
int bt_scan(int on);
/* The devices that the daemon knows (paired, or seen in a search), the paired ones first, then
 * the strongest: the count (at most max), or -1. */
int bt_devices(bt_device *out, int max);
/* Pairs with a device and marks it trusted: 0, or -1 with the reason. Takes up to a minute. */
int bt_pair(const char *address, char *err, size_t cap);
/* Removes a device and its keys: 0 or -1. */
int bt_forget(const char *address);
/* 1 when text has the form of an address. */
int bt_address_ok(const char *text);

#endif
