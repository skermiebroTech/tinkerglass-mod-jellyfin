// Starts a program with an init-style control socket: binds /dev/socket/<name>, exports ANDROID_SOCKET_<name>.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
int main(int argc, char **argv) {
    if (argc < 3) { fprintf(stderr, "usage: sockexec <name> <program> [args]\n"); return 2; }
    struct sockaddr_un a = { .sun_family = AF_UNIX };
    snprintf(a.sun_path, sizeof a.sun_path, "/dev/socket/%s", argv[1]);
    unlink(a.sun_path);
    int fd = socket(AF_UNIX, SOCK_STREAM, 0);
    if (fd < 0 || bind(fd, (struct sockaddr *)&a, sizeof a) < 0) { perror("bind"); return 1; }
    chmod(a.sun_path, 0660);
    char key[64], val[16];
    snprintf(key, sizeof key, "ANDROID_SOCKET_%s", argv[1]);
    snprintf(val, sizeof val, "%d", fd);
    setenv(key, val, 1);
    execvp(argv[2], argv + 2);
    perror("exec");
    return 1;
}
