/*
 * uio.c - UIO in Linux. See uio.h.
 */
#include <fcntl.h>
#include <poll.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>
#include "uio.h"

#define UIO_MAX 32

/* Read a one-line sysfs file into buf (without the newline); 0 = ok */
static int read_line(const char *path, char *buf, size_t len)
{
    FILE *f = fopen(path, "r");

    if (f == NULL)
        return -1;
    if (fgets(buf, (int)len, f) == NULL)
        buf[0] = '\0';
    fclose(f);
    buf[strcspn(buf, "\n")] = '\0';
    return 0;
}

/* N of /dev/uioN whose name is `name`, or -1 */
static int uio_find(const char *name)
{
    char path[64], line[64];

    for (int n = 0; n < UIO_MAX; n++)
    {
        snprintf(path, sizeof path, "/sys/class/uio/uio%d/name", n);
        if (read_line(path, line, sizeof line) == 0 && strcmp(line, name) == 0)
            return n;
    }
    fprintf(stderr, "no UIO device named %s (overlay loaded? sudo sh uio_bind.sh?)\n", name);
    return -1;
}

int uio_open(const char *name)
{
    char path[32];
    int n = uio_find(name), fd;

    if (n < 0)
        return -1;
    snprintf(path, sizeof path, "/dev/uio%d", n);
    fd = open(path, O_RDWR | O_SYNC);
    if (fd < 0)
        perror(path);
    return fd;
}

void uio_close(int fd)
{
    close(fd);
}

volatile void *uio_map(const char *name, size_t *size)
{
    char path[64], line[64];
    int n = uio_find(name), fd;
    void *p;

    if (n < 0)
        return NULL;
    snprintf(path, sizeof path, "/sys/class/uio/uio%d/maps/map0/size", n);
    if (read_line(path, line, sizeof line))
    {
        fprintf(stderr, "%s has no map0: does its node have a reg?\n", name);
        return NULL;
    }
    *size = strtoul(line, NULL, 0);
    snprintf(path, sizeof path, "/dev/uio%d", n);
    fd = open(path, O_RDWR | O_SYNC);
    if (fd < 0)
    {
        perror(path);
        return NULL;
    }
    p = mmap(NULL, *size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0); /* offset 0 = map0 */
    close(fd);
    if (p == MAP_FAILED)
    {
        perror("mmap uio");
        return NULL;
    }
    printf("%s: /dev/uio%d, %zu bytes of registers\n", name, n, *size);
    return p;
}

void uio_irq_enable(int fd)
{
    uint32_t one = 1;

    if (write(fd, &one, sizeof one) != sizeof one)
        perror("write uio");
}

int uio_irq_wait_any(const int *fds, int n, int timeout_ms, int *ready)
{
    struct pollfd pfd[UIO_MAX];
    int got, count = 0;

    if (n > UIO_MAX)
        return -1;
    for (int i = 0; i < n; i++)
    {
        pfd[i].fd = fds[i]; /* poll() skips negative descriptors */
        pfd[i].events = POLLIN;
        pfd[i].revents = 0;
        ready[i] = 0;
    }
    got = poll(pfd, n, timeout_ms);
    if (got <= 0)
        return got;
    for (int i = 0; i < n; i++)
    {
        uint32_t irq_count;

        if (fds[i] < 0 || !(pfd[i].revents & POLLIN))
            continue;
        if (read(fds[i], &irq_count, sizeof irq_count) != sizeof irq_count) /* at once: it is there */
            return -1;
        ready[i] = 1;
        count++;
    }
    return count;
}
