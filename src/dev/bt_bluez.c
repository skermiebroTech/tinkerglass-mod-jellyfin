// SPDX-License-Identifier: AGPL-3.0-or-later
/* BlueZ on the goggles: the firmware has the programs (BlueZ 5.37) but starts none of them. The
 * D-Bus calls go through the firmware's own libdbus, loaded at run time. */
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#include "../bt.h"
#include "tg_skermiebrotech_jellyfin_contract.h"

/* libdbus' public types, as its headers declare them */
typedef struct { const char *name, *message; unsigned int bits; void *pad; } DBusError;
typedef struct { void *p[16]; } DBusMessageIter;
typedef struct DBusConnection DBusConnection;
typedef struct DBusMessage DBusMessage;
#define BUS_SYSTEM 1

#define SYMBOLS(X) \
    X(void, dbus_error_init, (DBusError *)) \
    X(void, dbus_error_free, (DBusError *)) \
    X(DBusConnection *, dbus_bus_get_private, (int, DBusError *)) \
    X(void, dbus_connection_set_exit_on_disconnect, (DBusConnection *, int)) \
    X(void, dbus_connection_close, (DBusConnection *)) \
    X(void, dbus_connection_unref, (DBusConnection *)) \
    X(int, dbus_connection_get_is_connected, (DBusConnection *)) \
    X(DBusMessage *, dbus_message_new_method_call, (const char *, const char *, const char *, const char *)) \
    X(void, dbus_message_iter_init_append, (DBusMessage *, DBusMessageIter *)) \
    X(int, dbus_message_iter_append_basic, (DBusMessageIter *, int, const void *)) \
    X(int, dbus_message_iter_open_container, (DBusMessageIter *, int, const char *, DBusMessageIter *)) \
    X(int, dbus_message_iter_close_container, (DBusMessageIter *, DBusMessageIter *)) \
    X(DBusMessage *, dbus_connection_send_with_reply_and_block, (DBusConnection *, DBusMessage *, int, DBusError *)) \
    X(int, dbus_message_iter_init, (DBusMessage *, DBusMessageIter *)) \
    X(int, dbus_message_iter_get_arg_type, (DBusMessageIter *)) \
    X(void, dbus_message_iter_recurse, (DBusMessageIter *, DBusMessageIter *)) \
    X(int, dbus_message_iter_next, (DBusMessageIter *)) \
    X(void, dbus_message_iter_get_basic, (DBusMessageIter *, void *)) \
    X(void, dbus_message_unref, (DBusMessage *))
#define DECLARE(ret, name, args) static ret (*name) args;
SYMBOLS(DECLARE)

static DBusConnection *g_bus;
static char g_error[160];

#define BLUEZ "org.bluez"
#define ADAPTER "/org/bluez/hci0"

static int load(void) {
    static int state;       /* 1 loaded, -1 not there */
    if (state) return state > 0 ? 0 : -1;
    void *h = dlopen(TG_JELLYFIN_BT_DBUS_LIB, RTLD_NOW);
    state = -1;
    if (!h) return -1;
#define RESOLVE(ret, name, args) if (!(name = (ret (*) args)dlsym(h, #name))) return -1;
    SYMBOLS(RESOLVE)
    state = 1;
    return 0;
}

/* The connection to the system bus, or NULL while no bus daemon runs. A lost one is opened again. */
static DBusConnection *bus(void) {
    if (load()) return NULL;
    if (g_bus && !dbus_connection_get_is_connected(g_bus)) {
        dbus_connection_close(g_bus);
        dbus_connection_unref(g_bus);
        g_bus = NULL;
    }
    if (!g_bus) {
        DBusError e;
        dbus_error_init(&e);
        g_bus = dbus_bus_get_private(BUS_SYSTEM, &e);
        dbus_error_free(&e);
        /* libdbus ends the process when the bus goes away, unless told otherwise */
        if (g_bus) dbus_connection_set_exit_on_disconnect(g_bus, 0);
    }
    return g_bus;
}

/* Sends m and gives the answer, or NULL with the error's name and text in g_error. */
static DBusMessage *call(DBusMessage *m, int timeout_ms) {
    DBusError e;
    DBusConnection *b = bus();
    g_error[0] = 0;
    if (!b || !m) {
        if (m) dbus_message_unref(m);
        snprintf(g_error, sizeof g_error, "no bus");
        return NULL;
    }
    dbus_error_init(&e);
    DBusMessage *r = dbus_connection_send_with_reply_and_block(b, m, timeout_ms, &e);
    dbus_message_unref(m);
    if (!r) snprintf(g_error, sizeof g_error, "%s: %s", e.name ? e.name : "error", e.message ? e.message : "");
    dbus_error_free(&e);
    return r;
}

/* A call to the daemon; NULL when the library is not there. The library is loaded here: a
 * message is made before the first use of the bus. */
static DBusMessage *method(const char *path, const char *iface, const char *name) {
    return load() ? NULL : dbus_message_new_method_call(BLUEZ, path, iface, name);
}

static int done(DBusMessage *r) {
    if (!r) return -1;
    dbus_message_unref(r);
    return 0;
}

static int set_bool(const char *path, const char *iface, const char *prop, int value) {
    DBusMessage *m = method( path, "org.freedesktop.DBus.Properties", "Set");
    DBusMessageIter i, v;
    uint32_t b = (uint32_t)value;
    if (!m) return -1;
    dbus_message_iter_init_append(m, &i);
    dbus_message_iter_append_basic(&i, 's', &iface);
    dbus_message_iter_append_basic(&i, 's', &prop);
    dbus_message_iter_open_container(&i, 'v', "b", &v);
    dbus_message_iter_append_basic(&v, 'b', &b);
    dbus_message_iter_close_container(&i, &v);
    return done(call(m, 10000));
}

static const char *device_path(const char *address) {
    static char p[64];
    snprintf(p, sizeof p, ADAPTER "/dev_%s", address);
    for (char *c = p; *c; c++) if (*c == ':') *c = '_';
    return p;
}

int bt_address_ok(const char *t) {
    if (!t || strlen(t) != 17) return 0;
    for (int i = 0; i < 17; i++) {
        char c = t[i];
        if (i % 3 == 2 ? c != ':' : !((c >= '0' && c <= '9') || (c >= 'A' && c <= 'F') || (c >= 'a' && c <= 'f'))) return 0;
    }
    return 1;
}

/* Walks the daemon's objects: fn gets each property of each object that has iface. */
typedef void (*prop_fn)(void *user, const char *path, const char *key, int type, DBusMessageIter *value);
static int objects(const char *iface, prop_fn fn, void (*object)(void *user, const char *path), void *user) {
    DBusMessage *r = call(method( "/", "org.freedesktop.DBus.ObjectManager", "GetManagedObjects"), 5000);
    DBusMessageIter top, objs;
    if (!r) return -1;
    if (!dbus_message_iter_init(r, &top) || dbus_message_iter_get_arg_type(&top) != 'a') {
        dbus_message_unref(r);
        return -1;
    }
    dbus_message_iter_recurse(&top, &objs);
    for (; dbus_message_iter_get_arg_type(&objs) == 'e'; dbus_message_iter_next(&objs)) {
        DBusMessageIter oe, ifs;
        const char *path;
        dbus_message_iter_recurse(&objs, &oe);
        dbus_message_iter_get_basic(&oe, &path);
        dbus_message_iter_next(&oe);
        dbus_message_iter_recurse(&oe, &ifs);
        for (; dbus_message_iter_get_arg_type(&ifs) == 'e'; dbus_message_iter_next(&ifs)) {
            DBusMessageIter ie, props;
            const char *name;
            dbus_message_iter_recurse(&ifs, &ie);
            dbus_message_iter_get_basic(&ie, &name);
            if (strcmp(name, iface)) continue;
            if (object) object(user, path);
            dbus_message_iter_next(&ie);
            dbus_message_iter_recurse(&ie, &props);
            for (; dbus_message_iter_get_arg_type(&props) == 'e'; dbus_message_iter_next(&props)) {
                DBusMessageIter pe, v;
                const char *key;
                dbus_message_iter_recurse(&props, &pe);
                dbus_message_iter_get_basic(&pe, &key);
                dbus_message_iter_next(&pe);
                dbus_message_iter_recurse(&pe, &v);
                fn(user, path, key, dbus_message_iter_get_arg_type(&v), &v);
            }
        }
    }
    dbus_message_unref(r);
    return 0;
}

typedef struct { int found, powered; } adapter_state;

static void adapter_object(void *user, const char *path) {
    if (!strcmp(path, ADAPTER)) ((adapter_state *)user)->found = 1;
}

static void adapter_prop(void *user, const char *path, const char *key, int type, DBusMessageIter *v) {
    if (strcmp(path, ADAPTER) || strcmp(key, "Powered") || type != 'b') return;
    uint32_t b = 0;
    dbus_message_iter_get_basic(v, &b);
    ((adapter_state *)user)->powered = (int)b;
}

static int adapter(adapter_state *a) {
    memset(a, 0, sizeof *a);
    return objects("org.bluez.Adapter1", adapter_prop, adapter_object, a);
}

int bt_on(void) {
    adapter_state a;
    return adapter(&a) == 0 && a.found && a.powered;
}

/* ---- the start ---- */

static void wait_ms(int ms) {
    struct timespec ts = { ms / 1000, (long)(ms % 1000) * 1000000L };
    nanosleep(&ts, NULL);
}

/* Starts a program that runs on after this one, with no terminal and no open files of ours.
 * bus_socket: with the bus daemon's socket, bound here as init does it for a service (the
 * firmware's daemon takes its socket from ANDROID_SOCKET_<name>). */
static int spawn(char *const argv[], int bus_socket) {
    pid_t pid = fork();
    if (pid < 0) return -1;
    if (pid > 0) {
        int st;
        waitpid(pid, &st, 0);
        return WIFEXITED(st) && WEXITSTATUS(st) == 0 ? 0 : -1;
    }
    setsid();
    pid_t second = fork();
    if (second) _exit(second < 0);
    int null = open("/dev/null", O_RDWR);
    if (null >= 0) {
        dup2(null, 0);
        dup2(null, 1);
        dup2(null, 2);
    }
    for (int fd = 3; fd < 256; fd++) close(fd);
    signal(SIGTERM, SIG_DFL);
    signal(SIGINT, SIG_DFL);
    signal(SIGHUP, SIG_IGN);
    unsetenv("LD_PRELOAD");
    if (bus_socket) {
        struct sockaddr_un a = { .sun_family = AF_UNIX };
        char value[16];
        snprintf(a.sun_path, sizeof a.sun_path, "%s", TG_JELLYFIN_BT_BUS_SOCKET);
        unlink(a.sun_path);
        int fd = socket(AF_UNIX, SOCK_STREAM, 0);
        if (fd < 0 || bind(fd, (struct sockaddr *)&a, sizeof a) < 0) _exit(1);
        chmod(a.sun_path, 0660);
        snprintf(value, sizeof value, "%d", fd);
        setenv(TG_JELLYFIN_BT_BUS_SOCKET_ENV, value, 1);
    }
    execvp(argv[0], argv);
    _exit(127);
}

/* The bus daemon's configuration: a system bus on the socket, open to the goggles' programs. */
static int write_bus_config(char *path, size_t cap) {
    static const char text[] =
        "<!DOCTYPE busconfig PUBLIC \"-//freedesktop//DTD D-Bus Bus Configuration 1.0//EN\" \"http://www.freedesktop.org/standards/dbus/1.0/busconfig.dtd\">\n"
        "<busconfig>\n  <type>system</type>\n  <listen>unix:path=" TG_JELLYFIN_BT_BUS_SOCKET "</listen>\n  <auth>EXTERNAL</auth>\n"
        "  <policy context=\"default\">\n    <allow user=\"*\"/>\n    <allow own=\"*\"/>\n    <allow send_destination=\"*\" eavesdrop=\"true\"/>\n"
        "    <allow receive_sender=\"*\" eavesdrop=\"true\"/>\n    <allow send_type=\"method_call\"/>\n    <allow send_type=\"signal\"/>\n"
        "    <allow send_type=\"method_return\"/>\n    <allow send_type=\"error\"/>\n  </policy>\n</busconfig>\n";
    const char *run = getenv("TG_RUN_DIR");
    if (!run || (size_t)snprintf(path, cap, "%s/%s", run, TG_JELLYFIN_BT_BUS_CONFIG_FILE) >= cap) return -1;
    int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
    if (fd < 0) return -1;
    int ok = write(fd, text, sizeof text - 1) == (ssize_t)(sizeof text - 1);
    close(fd);
    return ok ? 0 : -1;
}

static int wait_for(int (*ready)(void), int seconds) {
    for (int i = 0; i < seconds * 4; i++) {
        if (ready()) return 0;
        wait_ms(250);
    }
    return ready() ? 0 : -1;
}

static int has_tty(void) { return access(TG_JELLYFIN_BT_TTY, F_OK) == 0; }
static int has_hci(void) { return access(TG_JELLYFIN_BT_HCI, F_OK) == 0; }
static int has_bus(void) { return bus() != NULL; }
static int has_adapter(void) {
    adapter_state a;
    return adapter(&a) == 0 && a.found;
}

int bt_start(void (*step)(void *user, const char *what), void *user, char *err, size_t cap) {
#define STEP(text) do { if (step) step(user, text); } while (0)
#define FAIL(text) do { snprintf(err, cap, "%s", text); return -1; } while (0)
    if (cap) err[0] = 0;
    if (load()) FAIL("The firmware's D-Bus library is not there");
    if (!has_hci()) {
        if (!has_tty()) {
            STEP("Loading the radio's driver");
            char *insmod[] = { "insmod", TG_JELLYFIN_BT_MODULE, NULL };
            spawn(insmod, 0);
            if (wait_for(has_tty, 3)) FAIL("The radio's driver did not load");
        }
        STEP("Starting the radio");
        char *attach[] = { "hciattach", "-n", TG_JELLYFIN_BT_TTY, TG_JELLYFIN_BT_TTY_TYPE, TG_JELLYFIN_BT_TTY_SPEED, NULL };
        if (spawn(attach, 0) || wait_for(has_hci, 15)) FAIL("The radio did not start");
    }
    if (!has_bus()) {
        char config[300], arg[340];
        STEP("Starting the message bus");
        if (write_bus_config(config, sizeof config)) FAIL("Cannot write the bus configuration");
        snprintf(arg, sizeof arg, "--config-file=%s", config);
        char *daemon[] = { "dbus-daemon", arg, "--nofork", NULL };
        if (spawn(daemon, 1) || wait_for(has_bus, 6)) FAIL("The message bus did not start");
    }
    if (!has_adapter()) {
        STEP("Starting the Bluetooth service");
        /* Without its AVRCP part the daemon does not listen for the speaker's button channel: the
         * player has that channel then, with the play state and the speaker's own volume. */
        /* an option with a value makes GLib convert it from the locale's character set, and the
         * firmware has no converter from its default, ASCII: the daemon ended at once (seen on hardware) */
        setenv("CHARSET", "UTF-8", 1);
        char *bluetoothd[] = { "bluetoothd-main", "-n", "-P", TG_JELLYFIN_BT_DAEMON_OFF, NULL };
        if (spawn(bluetoothd, 0) || wait_for(has_adapter, 12)) FAIL("The Bluetooth service did not start");
    }
    STEP("Switching Bluetooth on");
    if (set_bool(ADAPTER, "org.bluez.Adapter1", "Powered", 1) || !bt_on()) FAIL("The adapter did not switch on");
    return 0;
}

/* ---- devices ---- */

int bt_scan(int on) {
    if (!on) return done(call(method( ADAPTER, "org.bluez.Adapter1", "StopDiscovery"), 10000));
    /* classic Bluetooth only: speakers are there, and the many low-energy beacons are not */
    DBusMessage *m = method( ADAPTER, "org.bluez.Adapter1", "SetDiscoveryFilter");
    DBusMessageIter i, a, e, v;
    const char *k = "Transport", *t = "bredr";
    if (!m) return -1;
    dbus_message_iter_init_append(m, &i);
    dbus_message_iter_open_container(&i, 'a', "{sv}", &a);
    dbus_message_iter_open_container(&a, 'e', NULL, &e);
    dbus_message_iter_append_basic(&e, 's', &k);
    dbus_message_iter_open_container(&e, 'v', "s", &v);
    dbus_message_iter_append_basic(&v, 's', &t);
    dbus_message_iter_close_container(&e, &v);
    dbus_message_iter_close_container(&a, &e);
    dbus_message_iter_close_container(&i, &a);
    done(call(m, 10000));
    if (done(call(method( ADAPTER, "org.bluez.Adapter1", "StartDiscovery"), 10000)) == 0) return 0;
    return strstr(g_error, "InProgress") ? 0 : -1;
}

typedef struct { bt_device *out; int max, n; char path[64]; } device_list;

static void device_object(void *user, const char *path) {
    device_list *l = user;
    snprintf(l->path, sizeof l->path, "%s", path);
    if (l->n < l->max) memset(&l->out[l->n++], 0, sizeof *l->out);
    else l->path[0] = 0;
}

static void device_prop(void *user, const char *path, const char *key, int type, DBusMessageIter *v) {
    device_list *l = user;
    if (!l->n || strcmp(path, l->path)) return;
    bt_device *d = &l->out[l->n - 1];
    const char *s = NULL;
    uint32_t b = 0;
    if (type == 's' && (!strcmp(key, "Address") || !strcmp(key, "Name") || !strcmp(key, "Icon"))) {
        dbus_message_iter_get_basic(v, &s);
        if (!s) return;
        if (key[0] == 'A') snprintf(d->address, sizeof d->address, "%s", s);
        else if (key[0] == 'N') snprintf(d->name, sizeof d->name, "%s", s);
        else if (!strncmp(s, "audio", 5)) d->audio = 1;
    } else if (type == 'b' && !strcmp(key, "Paired")) {
        dbus_message_iter_get_basic(v, &b);
        d->paired = (int)b;
    } else if (type == 'n' && !strcmp(key, "RSSI")) {
        int16_t r = 0;
        dbus_message_iter_get_basic(v, &r);
        d->rssi = r;
    } else if (type == 'a' && !strcmp(key, "UUIDs")) {
        DBusMessageIter a;
        dbus_message_iter_recurse(v, &a);
        for (; dbus_message_iter_get_arg_type(&a) == 's'; dbus_message_iter_next(&a)) {
            dbus_message_iter_get_basic(&a, &s);
            if (s && !strncmp(s, "0000110b", 8)) d->audio = 1;      /* the audio sink of A2DP */
        }
    }
}

static int before(const bt_device *a, const bt_device *b) {
    if (a->paired != b->paired) return a->paired;
    if (a->audio != b->audio) return a->audio;
    if (!a->rssi != !b->rssi) return a->rssi != 0;
    return a->rssi > b->rssi;
}

int bt_devices(bt_device *out, int max) {
    device_list l = { .out = out, .max = max };
    if (objects("org.bluez.Device1", device_prop, device_object, &l)) return -1;
    int n = 0;
    for (int i = 0; i < l.n; i++) if (bt_address_ok(out[i].address)) out[n++] = out[i];
    for (int i = 1; i < n; i++) {
        bt_device d = out[i];
        int j = i;
        for (; j > 0 && before(&d, &out[j - 1]); j--) out[j] = out[j - 1];
        out[j] = d;
    }
    return n;
}

/* A daemon's error as a sentence for the screen. */
static void explain(char *err, size_t cap) {
    const char *text = strstr(g_error, "AuthenticationFailed") || strstr(g_error, "AuthenticationRejected") ? "The device refused. Put it in its pairing mode."
                       : strstr(g_error, "AuthenticationCanceled") || strstr(g_error, "AuthenticationTimeout") ? "The device did not answer in time."
                       : strstr(g_error, "ConnectionAttemptFailed") || strstr(g_error, "NoReply") ? "The device did not answer. Is it on and near?"
                       : strstr(g_error, "UnknownObject") || strstr(g_error, "DoesNotExist") ? "The device is not known now. Search again."
                       : "The Bluetooth service gave an error.";
    snprintf(err, cap, "%s", text);
}

int bt_pair(const char *address, char *err, size_t cap) {
    if (cap) err[0] = 0;
    if (!bt_address_ok(address)) {
        snprintf(err, cap, "Not a Bluetooth address");
        return -1;
    }
    const char *path = device_path(address);
    if (done(call(method( path, "org.bluez.Device1", "Pair"), 60000)) && !strstr(g_error, "AlreadyExists")) {
        explain(err, cap);
        return -1;
    }
    /* trusted: the daemon lets the speaker's own connections in without a question */
    set_bool(path, "org.bluez.Device1", "Trusted", 1);
    return 0;
}

int bt_forget(const char *address) {
    if (!bt_address_ok(address)) return -1;
    DBusMessage *m = method( ADAPTER, "org.bluez.Adapter1", "RemoveDevice");
    DBusMessageIter i;
    const char *p = device_path(address);
    if (!m) return -1;
    dbus_message_iter_init_append(m, &i);
    dbus_message_iter_append_basic(&i, 'o', &p);
    return done(call(m, 10000));
}
