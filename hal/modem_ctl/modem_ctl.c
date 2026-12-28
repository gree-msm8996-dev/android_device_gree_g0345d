#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static void klog(const char *msg) {
    int fd = open("/dev/kmsg", O_WRONLY);
    if (fd >= 0) {
        (void)write(fd, msg, strlen(msg));
        close(fd);
    }
    fprintf(stderr, "%s", msg);
}

int main(int argc, char **argv) {
    const char *action = (argc > 1) ? argv[1] : "start";
    char logbuf[256];
    if (strcmp(action, "start") == 0) {
        sleep(1);
    }
    DIR *dir = opendir("/sys/class/remoteproc");
    if (!dir) {
        snprintf(logbuf, sizeof(logbuf), "modem_ctl: opendir failed: %s\n", strerror(errno));
        klog(logbuf);
        return 1;
    }
    struct dirent *de;
    int found = 0;
    while ((de = readdir(dir)) != NULL) {
        if (strncmp(de->d_name, "remoteproc", 10) != 0) continue;
        char npath[128], spath[128], name[128] = {0};
        snprintf(npath, sizeof(npath), "/sys/class/remoteproc/%s/name", de->d_name);
        int nfd = open(npath, O_RDONLY);
        if (nfd < 0) continue;
        ssize_t n = read(nfd, name, sizeof(name) - 1);
        close(nfd);
        if (n <= 0) continue;
        if (!strstr(name, "2080000") && !strstr(name, "mss")) continue;
        found = 1;
        snprintf(spath, sizeof(spath), "/sys/class/remoteproc/%s/state", de->d_name);
        int sfd = open(spath, O_WRONLY);
        if (sfd < 0) {
            snprintf(logbuf, sizeof(logbuf), "modem_ctl: open %s failed: %s\n", spath, strerror(errno));
            klog(logbuf);
            closedir(dir);
            return 2;
        }
        ssize_t w = write(sfd, action, strlen(action));
        int err = errno;
        close(sfd);
        if (w < 0) {
            snprintf(logbuf, sizeof(logbuf), "modem_ctl: write '%s' to %s (%s) failed: %s (%d)\n",
                     action, spath, name, strerror(err), err);
            klog(logbuf);
            closedir(dir);
            return 3;
        }
        snprintf(logbuf, sizeof(logbuf), "modem_ctl: wrote '%s' to %s OK\n", action, spath);
        klog(logbuf);
    }
    closedir(dir);
    if (!found) {
        klog("modem_ctl: no 2080000/mss remoteproc found\n");
        return 4;
    }
    return 0;
}
