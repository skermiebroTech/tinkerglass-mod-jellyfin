// Bench tool: BlueZ pairing and a bluealsa test tone over D-Bus. Uses the device's own libdbus.so at run time.
#include <dlfcn.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

typedef struct { const char *name, *message; unsigned int bits; void *pad; } DBusError;
typedef struct { void *p[16]; } DBusMessageIter;
typedef struct DBusConnection DBusConnection;
typedef struct DBusMessage DBusMessage;

#define F(ret, name, args) static ret (*name) args;
F(void, dbus_error_init, (DBusError *))
F(DBusConnection *, dbus_bus_get, (int, DBusError *))
F(DBusMessage *, dbus_message_new_method_call, (const char *, const char *, const char *, const char *))
F(void, dbus_message_iter_init_append, (DBusMessage *, DBusMessageIter *))
F(int, dbus_message_iter_append_basic, (DBusMessageIter *, int, const void *))
F(int, dbus_message_iter_open_container, (DBusMessageIter *, int, const char *, DBusMessageIter *))
F(int, dbus_message_iter_close_container, (DBusMessageIter *, DBusMessageIter *))
F(DBusMessage *, dbus_connection_send_with_reply_and_block, (DBusConnection *, DBusMessage *, int, DBusError *))
F(int, dbus_message_iter_init, (DBusMessage *, DBusMessageIter *))
F(int, dbus_message_iter_get_arg_type, (DBusMessageIter *))
F(void, dbus_message_iter_recurse, (DBusMessageIter *, DBusMessageIter *))
F(int, dbus_message_iter_next, (DBusMessageIter *))
F(void, dbus_message_iter_get_basic, (DBusMessageIter *, void *))
F(void, dbus_message_unref, (DBusMessage *))

static DBusConnection *bus;

static void load(void) {
    void *h = dlopen("libdbus.so", RTLD_NOW);
    if (!h) { fprintf(stderr, "libdbus: %s\n", dlerror()); exit(1); }
#define L(n) if (!(n = dlsym(h, #n))) { fprintf(stderr, "missing %s\n", #n); exit(1); }
    L(dbus_error_init) L(dbus_bus_get) L(dbus_message_new_method_call) L(dbus_message_iter_init_append)
    L(dbus_message_iter_append_basic) L(dbus_message_iter_open_container) L(dbus_message_iter_close_container)
    L(dbus_connection_send_with_reply_and_block) L(dbus_message_iter_init) L(dbus_message_iter_get_arg_type)
    L(dbus_message_iter_recurse) L(dbus_message_iter_next) L(dbus_message_iter_get_basic) L(dbus_message_unref)
    DBusError e; dbus_error_init(&e);
    bus = dbus_bus_get(1, &e);
    if (!bus) { fprintf(stderr, "bus: %s\n", e.message ? e.message : "?"); exit(1); }
}

static DBusMessage *call(DBusMessage *m, int timeout_ms) {
    DBusError e; dbus_error_init(&e);
    DBusMessage *r = dbus_connection_send_with_reply_and_block(bus, m, timeout_ms, &e);
    dbus_message_unref(m);
    if (!r) fprintf(stderr, "error: %s: %s\n", e.name ? e.name : "?", e.message ? e.message : "?");
    return r;
}

static int simple(const char *dest, const char *path, const char *iface, const char *method, const char *str, int ms) {
    DBusMessage *m = dbus_message_new_method_call(dest, path, iface, method);
    if (str) { DBusMessageIter i; dbus_message_iter_init_append(m, &i); dbus_message_iter_append_basic(&i, 's', &str); }
    DBusMessage *r = call(m, ms);
    if (!r) return 1;
    dbus_message_unref(r);
    printf("%s.%s: ok\n", iface, method);
    return 0;
}

static int set_bool(const char *path, const char *iface, const char *prop, int v) {
    DBusMessage *m = dbus_message_new_method_call("org.bluez", path, "org.freedesktop.DBus.Properties", "Set");
    DBusMessageIter i, s; uint32_t b = v;
    dbus_message_iter_init_append(m, &i);
    dbus_message_iter_append_basic(&i, 's', &iface);
    dbus_message_iter_append_basic(&i, 's', &prop);
    dbus_message_iter_open_container(&i, 'v', "b", &s);
    dbus_message_iter_append_basic(&s, 'b', &b);
    dbus_message_iter_close_container(&i, &s);
    DBusMessage *r = call(m, 10000);
    if (!r) return 1;
    dbus_message_unref(r);
    printf("%s=%d: ok\n", prop, v);
    return 0;
}

// Prints the properties in `want` (comma list) of every object that has `iface`.
static int objects(const char *dest, const char *iface, const char *want) {
    DBusMessage *r = call(dbus_message_new_method_call(dest, "/", "org.freedesktop.DBus.ObjectManager", "GetManagedObjects"), 10000);
    if (!r) return 1;
    DBusMessageIter top, objs;
    dbus_message_iter_init(r, &top);
    dbus_message_iter_recurse(&top, &objs);
    for (; dbus_message_iter_get_arg_type(&objs) == 'e'; dbus_message_iter_next(&objs)) {
        DBusMessageIter oe, ifs; const char *path;
        dbus_message_iter_recurse(&objs, &oe);
        dbus_message_iter_get_basic(&oe, &path);
        dbus_message_iter_next(&oe);
        dbus_message_iter_recurse(&oe, &ifs);
        for (; dbus_message_iter_get_arg_type(&ifs) == 'e'; dbus_message_iter_next(&ifs)) {
            DBusMessageIter ie, props; const char *name;
            dbus_message_iter_recurse(&ifs, &ie);
            dbus_message_iter_get_basic(&ie, &name);
            if (strcmp(name, iface)) continue;
            printf("%s", path);
            dbus_message_iter_next(&ie);
            dbus_message_iter_recurse(&ie, &props);
            for (; dbus_message_iter_get_arg_type(&props) == 'e'; dbus_message_iter_next(&props)) {
                DBusMessageIter pe, v; const char *key; char pat[64];
                dbus_message_iter_recurse(&props, &pe);
                dbus_message_iter_get_basic(&pe, &key);
                snprintf(pat, sizeof pat, ",%s,", key);
                if (!strstr(want, pat)) continue;
                dbus_message_iter_next(&pe);
                dbus_message_iter_recurse(&pe, &v);
                int t = dbus_message_iter_get_arg_type(&v);
                if (t == 's' || t == 'o') { const char *s; dbus_message_iter_get_basic(&v, &s); printf(" | %s=%s", key, s); }
                else if (t == 'b') { uint32_t b; dbus_message_iter_get_basic(&v, &b); printf(" | %s=%u", key, b); }
                else if (t == 'n' || t == 'q') { uint16_t n; dbus_message_iter_get_basic(&v, &n); printf(" | %s=%d", key, t == 'n' ? (int16_t)n : n); }
                else if (t == 'u') { uint32_t u; dbus_message_iter_get_basic(&v, &u); printf(" | %s=%u", key, u); }
                else if (t == 'y') { uint8_t y; dbus_message_iter_get_basic(&v, &y); printf(" | %s=%u", key, y); }
                else if (t == 'a') {
                    DBusMessageIter a; dbus_message_iter_recurse(&v, &a);
                    printf(" | %s=", key);
                    for (; dbus_message_iter_get_arg_type(&a) == 's'; dbus_message_iter_next(&a)) {
                        const char *s; dbus_message_iter_get_basic(&a, &s); printf("%.8s ", s);
                    }
                }
            }
            printf("\n");
        }
    }
    dbus_message_unref(r);
    return 0;
}

static const char *devpath(const char *addr) {
    static char p[64];
    snprintf(p, sizeof p, "/org/bluez/hci0/dev_%s", addr);
    for (char *c = p; *c; c++) if (*c == ':') *c = '_';
    return p;
}

static int tone(const char *pcm, int rate, double secs, double level) {
    DBusMessage *r = call(dbus_message_new_method_call("org.bluealsa", pcm, "org.bluealsa.PCM1", "Open"), 10000);
    if (!r) return 1;
    DBusMessageIter i; int fd = -1, ctl = -1;
    dbus_message_iter_init(r, &i);
    dbus_message_iter_get_basic(&i, &fd);
    dbus_message_iter_next(&i);
    dbus_message_iter_get_basic(&i, &ctl);
    printf("PCM open: fd=%d ctl=%d, %d Hz, %.1f s, level %.2f\n", fd, ctl, rate, secs, level);
    fflush(stdout);
    int16_t buf[2 * 1024];
    long total = (long)(rate * secs), done = 0;
    double freqs[3] = { 1000, 1500, 440 };
    while (done < total) {
        int n = total - done < 1024 ? (int)(total - done) : 1024;
        for (int k = 0; k < n; k++) {
            long s = done + k;
            double f = freqs[(int)(3.0 * s / total) % 3];
            double env = fmin(1.0, fmin(s / 2000.0, (total - s) / 2000.0));
            int16_t v = (int16_t)(32767 * level * env * sin(2 * M_PI * f * s / rate));
            buf[2 * k] = buf[2 * k + 1] = v;
        }
        ssize_t w = write(fd, buf, (size_t)n * 4);
        if (w < 0) { perror("write"); return 1; }
        done += n;
    }
    printf("wrote %ld frames\n", done);
    sleep(1);
    close(fd); close(ctl);
    return 0;
}

static int pcms(void) {
    DBusMessage *r = call(dbus_message_new_method_call("org.bluealsa", "/org/bluealsa", "org.bluealsa.Manager1", "GetPCMs"), 10000);
    if (!r) return 1;
    DBusMessageIter top, objs; int n = 0;
    dbus_message_iter_init(r, &top);
    dbus_message_iter_recurse(&top, &objs);
    for (; dbus_message_iter_get_arg_type(&objs) == 'e'; dbus_message_iter_next(&objs), n++) {
        DBusMessageIter oe, props; const char *path;
        dbus_message_iter_recurse(&objs, &oe);
        dbus_message_iter_get_basic(&oe, &path);
        printf("%s", path);
        dbus_message_iter_next(&oe);
        dbus_message_iter_recurse(&oe, &props);
        for (; dbus_message_iter_get_arg_type(&props) == 'e'; dbus_message_iter_next(&props)) {
            DBusMessageIter pe, v; const char *key;
            dbus_message_iter_recurse(&props, &pe);
            dbus_message_iter_get_basic(&pe, &key);
            dbus_message_iter_next(&pe);
            dbus_message_iter_recurse(&pe, &v);
            int t = dbus_message_iter_get_arg_type(&v);
            if (t == 's' || t == 'o') { const char *x; dbus_message_iter_get_basic(&v, &x); printf(" | %s=%s", key, x); }
            else if (t == 'q' || t == 'n') { uint16_t x; dbus_message_iter_get_basic(&v, &x); printf(" | %s=0x%x(%u)", key, x, x); }
            else if (t == 'u') { uint32_t x; dbus_message_iter_get_basic(&v, &x); printf(" | %s=%u", key, x); }
            else if (t == 'y') { uint8_t x; dbus_message_iter_get_basic(&v, &x); printf(" | %s=%u", key, x); }
            else if (t == 'b') { uint32_t x; dbus_message_iter_get_basic(&v, &x); printf(" | %s=%u", key, x); }
        }
        printf("\n");
    }
    printf("%d PCM(s)\n", n);
    dbus_message_unref(r);
    return 0;
}

static int bredr_filter(void) {
    DBusMessage *m = dbus_message_new_method_call("org.bluez", "/org/bluez/hci0", "org.bluez.Adapter1", "SetDiscoveryFilter");
    DBusMessageIter i, a, e, v; const char *k = "Transport", *t = "bredr";
    dbus_message_iter_init_append(m, &i);
    dbus_message_iter_open_container(&i, 'a', "{sv}", &a);
    dbus_message_iter_open_container(&a, 'e', NULL, &e);
    dbus_message_iter_append_basic(&e, 's', &k);
    dbus_message_iter_open_container(&e, 'v', "s", &v);
    dbus_message_iter_append_basic(&v, 's', &t);
    dbus_message_iter_close_container(&e, &v);
    dbus_message_iter_close_container(&a, &e);
    dbus_message_iter_close_container(&i, &a);
    DBusMessage *r = call(m, 10000);
    if (!r) return 1;
    dbus_message_unref(r);
    printf("filter bredr: ok\n");
    return 0;
}

int main(int argc, char **argv) {
    const char *c = argc > 1 ? argv[1] : "";
    load();
    if (!strcmp(c, "power")) return set_bool("/org/bluez/hci0", "org.bluez.Adapter1", "Powered", 1);
    if (!strcmp(c, "adapter")) return objects("org.bluez", "org.bluez.Adapter1", ",Address,Name,Powered,Discovering,Pairable,");
    if (!strcmp(c, "scan") && argc > 2) {
        if (bredr_filter()) return 1;
        if (simple("org.bluez", "/org/bluez/hci0", "org.bluez.Adapter1", "StartDiscovery", NULL, 10000)) return 1;
        sleep((unsigned)atoi(argv[2]));
        simple("org.bluez", "/org/bluez/hci0", "org.bluez.Adapter1", "StopDiscovery", NULL, 10000);
        return 0;
    }
    if (!strcmp(c, "devices")) return objects("org.bluez", "org.bluez.Device1", ",Address,Name,Icon,Paired,Connected,Trusted,RSSI,UUIDs,");
    if (!strcmp(c, "pair") && argc > 2) return simple("org.bluez", devpath(argv[2]), "org.bluez.Device1", "Pair", NULL, 60000);
    if (!strcmp(c, "trust") && argc > 2) return set_bool(devpath(argv[2]), "org.bluez.Device1", "Trusted", 1);
    if (!strcmp(c, "connect") && argc > 2) return simple("org.bluez", devpath(argv[2]), "org.bluez.Device1", "Connect", NULL, 60000);
    if (!strcmp(c, "disconnect") && argc > 2) return simple("org.bluez", devpath(argv[2]), "org.bluez.Device1", "Disconnect", NULL, 30000);
    if (!strcmp(c, "remove") && argc > 2) {
        DBusMessage *m = dbus_message_new_method_call("org.bluez", "/org/bluez/hci0", "org.bluez.Adapter1", "RemoveDevice");
        DBusMessageIter i; const char *p = devpath(argv[2]);
        dbus_message_iter_init_append(m, &i); dbus_message_iter_append_basic(&i, 'o', &p);
        DBusMessage *r = call(m, 10000); if (!r) return 1; dbus_message_unref(r); printf("removed\n"); return 0;
    }
    if (!strcmp(c, "pcms")) return pcms();
    if (!strcmp(c, "tone") && argc > 5) return tone(argv[2], atoi(argv[3]), atof(argv[4]), atof(argv[5]));
    fprintf(stderr, "usage: btool power|adapter|scan <s>|devices|pair|trust|connect|disconnect|remove <addr>|pcms|tone <pcm> <rate> <s> <level>\n");
    return 2;
}
