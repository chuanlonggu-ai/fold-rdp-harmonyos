#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
static int64_t ns(void) {
  struct timespec t;
  clock_gettime(CLOCK_MONOTONIC, &t);
  return (int64_t)t.tv_sec * 1000000000 + t.tv_nsec;
}
int main(int argc, char **argv) {
  if (argc != 4 && argc != 5)
    return 2;
  int legacy = argc == 5 && strcmp(argv[4], "legacy") == 0;
  int s = socket(AF_INET, SOCK_STREAM, 0), one = 1;
  struct sockaddr_in a = {.sin_family = AF_INET,
                          .sin_port = htons((unsigned short)atoi(argv[1]))};
  inet_pton(AF_INET, "10.0.2.2", &a.sin_addr);
  alarm(12);
  if (connect(s, (struct sockaddr *)&a, sizeof(a)))
    return 3;
  setsockopt(s, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));
  int64_t best = INT64_MAX, lo = 0, hi = 0;
  for (int i = 0; i < 16; i++) {
    uint8_t times[8];
    int64_t t0 = ns(), host = 0;
    if (send(s, "T", 1, 0) != 1 || recv(s, times, 8, MSG_WAITALL) != 8)
      return 4;
    int64_t t1 = ns();
    for (int j = 0; j < 8; j++)
      host = host * 256 + times[j];
    if (t1 - t0 < best) {
      best = t1 - t0;
      lo = host - t1;
      hi = host - t0;
    }
  }
  close(s);
  int fd[2] = {-1, -1}, capacity = 0, padding = 0;
  char line[96];
  int n = snprintf(line, sizeof(line), "move to %s %s\n", argv[2], argv[3]);
  if (n <= 0 || n >= (int)sizeof(line))
    return 5;
  if (!legacy) {
    if (pipe(fd) != 0)
      return 5;
    capacity = fcntl(fd[1], F_GETPIPE_SZ);
    if (capacity <= n || capacity > 1048576)
      return 5;
    padding = capacity - n;
    char *pad = calloc((size_t)padding, 1);
    if (!pad || write(fd[1], pad, padding) != padding)
      return 5;
    free(pad);
  }
  int64_t launch = ns(), t = launch;
  pid_t child = fork();
  if (child < 0)
    return 5;
  if (!child) {
    if (!legacy) {
      close(fd[0]);
      if (dup2(fd[1], STDOUT_FILENO) < 0)
        _exit(5);
      close(fd[1]);
    }
    execl("/system/bin/uinput", "uinput", "-M", "-m", argv[2], argv[3], "-i",
          "60", "-d", "0", "-i", "55", "-u", "0", (char *)0);
    _exit(6);
  }
  if (!legacy) {
    close(fd[1]);
    int bytes = 0;
    for (int i = 0; i < 1500 && bytes < capacity; i++) {
      if (ioctl(fd[0], FIONREAD, &bytes) != 0)
        return 5;
      if (bytes < capacity)
        usleep(1000);
    }
    // uinput flushes its move label before MOVE, and its down label
    // before constructing BUTTON_DOWN. Exactly the first label fills the
    // pipe. DOWN cannot be submitted until this parent drains the pipe.
    if (bytes != capacity)
      return 5;
    usleep(110000);
    t = ns(); // Earlier than the actual button event, including wake-up.
    int total = 0, kept = 0;
    char labels[192] = {0}, buf[2048];
    ssize_t got;
    while ((got = read(fd[0], buf, sizeof(buf))) > 0) {
      for (int j = 0; j < got; j++, total++) {
        if (total < padding) {
          if (buf[j] != 0)
            return 5;
        } else if (kept < (int)sizeof(labels) - 1) {
          labels[kept++] = buf[j];
        } else
          return 5;
      }
    }
    close(fd[0]);
    char expected[192];
    snprintf(expected, sizeof(expected), "%spress down 0\nlift up button 0\n",
             line);
    if (got < 0 || strcmp(labels, expected) != 0)
      return 5;
  } else {
    t += 60000000; // The explicit wait necessarily precedes BUTTON_DOWN.
  }
  int status = 0;
  if (waitpid(child, &status, 0) < 0 || !WIFEXITED(status) ||
      WEXITSTATUS(status))
    return 7;
  printf("LAUNCH %lld\n", (long long)(launch + lo));
  printf("BOUND %lld %lld %lld\n", (long long)(t + lo), (long long)(t + hi),
         (long long)best);
  return 0;
}
