#define _GNU_SOURCE
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#include <errno.h>
#include <stddef.h>
#include <sys/socket.h>
#include <sys/un.h>

int main(void) {
    char name[128] = {0};
    int f = open("/data/adb/lspd/monitor", O_RDONLY | O_CLOEXEC);
    if (f < 0) { perror("open monitor"); return 1; }
    ssize_t n = read(f, name, sizeof name - 1);
    close(f);
    if (n <= 0) { fprintf(stderr, "empty monitor\n"); return 1; }
    name[n] = 0;
    while (n > 0 && (name[n-1] == '\n' || name[n-1] == '\r' || name[n-1] == ' ')) name[--n] = 0;
    int s = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (s < 0) { perror("socket"); return 1; }
    struct sockaddr_un sa;
    memset(&sa, 0, sizeof sa);
    sa.sun_family = AF_UNIX;
    if (strlen(name) >= sizeof(sa.sun_path) - 1) { fprintf(stderr, "name too long\n"); return 1; }
    memcpy(sa.sun_path + 1, name, strlen(name));
    socklen_t len = offsetof(struct sockaddr_un, sun_path) + 1 + strlen(name);
    if (connect(s, (struct sockaddr*)&sa, len) != 0) { perror("connect"); return 1; }
    int one = 1;
    if (write(s, &one, 4) != 4) { perror("write"); return 1; }
    unsigned char buf[32];
    ssize_t r = read(s, buf, sizeof buf);
    printf("trigger sent, reply=%zd\n", r);
    return 0;
}
