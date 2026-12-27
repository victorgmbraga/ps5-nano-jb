// SPDX-License-Identifier: GPL-3.0-or-later
/*
 * Resident loopback-only ELF loader daemon (127.0.0.1:9021).
 *
 * Spawned directly by runner.elf at the end of the Nano JB sequence so native
 * PS5 homebrew apps (such as ProsperoStore) have local port 9021 ready out of
 * the box without exposing a LAN listener or HTTP GET endpoint.
 *
 * Keeps process name "elfldr.elf" for deduplication and clean handoff if the
 * user explicitly starts a LAN-facing ELF Loader from Nano Store later.
 */

#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/syscall.h>
#include <sys/time.h>
#include <unistd.h>

#include <ps5/kernel.h>

#include "elfldr.h"
#include "elfldr_loopback.h"
#include "log.h"
#include "proc_find.h"
#include "selfldr.h"

static volatile sig_atomic_t g_stop = 0;

static void on_sigterm(int sig) {
  (void)sig;
  g_stop = 1;
}

static void ps5_log_msg(const char *msg) {
  if (msg) {
    LOG_PUTS(msg);
  }
}

/* Upstream selfldr_spawn() unconditionally calls rdup(ppid, stdio_fd), which
 * fails if stdio_fd < 0 (pipe=0). Substitute /dev/null cleanly when pipe=0. */
static pid_t ps5_spawn_self(int stdio_fd, char *const argv[],
                            uint8_t *self, size_t self_size) {
  int devnull = -1;
  int use_fd = stdio_fd;

  if (use_fd < 0) {
    int open_flags = O_RDWR;
#ifdef O_CLOEXEC
    open_flags |= O_CLOEXEC;
#endif
    devnull = open("/dev/null", open_flags);
    if (devnull < 0) {
      LOG_PERROR("open(/dev/null)");
      return -1;
    }
    use_fd = devnull;
  }

  pid_t pid = selfldr_spawn(use_fd, argv, self, self_size);
  if (devnull >= 0) {
    close(devnull);
  }
  return pid;
}

static const wkal_elfldr_ops_t ps5_elfldr_ops = {
    .sanity_check = elfldr_sanity_check,
    .spawn_elf = elfldr_spawn,
    .spawn_self = ps5_spawn_self,
    .log_msg = ps5_log_msg,
};

static int enable_debug_mode(void) {
  uint8_t qa_flags[16];
  uint32_t sec_flags = 0;
  uint8_t utok_flags = 0;
  uint8_t target_id = 0;

  if (kernel_get_targetid(&target_id) != 0) return -1;
  if (kernel_get_secflags(&sec_flags) != 0) return -1;
  if (kernel_get_utokflags(&utok_flags) != 0) return -1;
  if (kernel_get_qaflags(qa_flags) != 0) return -1;

  if (target_id != 0x82 && kernel_set_targetid(0x82) != 0) return -1;
  if ((utok_flags & 0x01u) != 0x01u && kernel_set_utokflags(utok_flags | 0x01u) != 0) return -1;
  if ((sec_flags & 0x14u) != 0x14u && kernel_set_secflags(sec_flags | 0x14u) != 0) return -1;
  if ((qa_flags[1] & 0x03u) != 0x03u || (qa_flags[2] & 0x01u) != 0x01u) {
    qa_flags[1] |= 0x03u;
    qa_flags[2] |= 0x01u;
    if (kernel_set_qaflags(qa_flags) != 0) return -1;
  }
  return 0;
}

static int stop_previous_elfldr(void) {
  for (int round = 0; round < 5; round++) {
    pid_t pid = wkal_find_pid("elfldr.elf");
    if (pid == 0) {
      return 0;
    }
    if (pid < 0) {
      LOG_PUTS("elfldr-loopback: wkal_find_pid failed");
      return -1;
    }

    if (kill(pid, SIGTERM) != 0) {
      if (errno == ESRCH) {
        continue;
      }
      LOG_PERROR("kill(SIGTERM)");
      return -1;
    }

    int exited = 0;
    for (int t = 0; t < 10; t++) {
      usleep(100000);
      if (kill(pid, 0) != 0 && errno == ESRCH) {
        exited = 1;
        break;
      }
    }
    if (exited) {
      continue;
    }

    if (kill(pid, SIGKILL) != 0 && errno != ESRCH) {
      LOG_PERROR("kill(SIGKILL)");
      return -1;
    }
    usleep(500000);
  }

  return (wkal_find_pid("elfldr.elf") == 0) ? 0 : -1;
}

static void configure_client_socket(int fd) {
  (void)fcntl(fd, F_SETFD, FD_CLOEXEC);
#ifdef SO_NOSIGPIPE
  int opt = 1;
  (void)setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &opt, sizeof(opt));
#endif
  struct timeval tv;
  tv.tv_sec = WKAL_ELFLDR_IO_TIMEOUT_SEC;
  tv.tv_usec = 0;
  (void)setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
  (void)setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
}

static int serve_loopback(uint16_t port) {
  struct sockaddr_in srvaddr;
  struct sockaddr_in cliaddr;
  socklen_t socklen;
  int reuse = 1;

  int srvfd = socket(AF_INET, SOCK_STREAM, 0);
  if (srvfd < 0) {
    LOG_PERROR("socket");
    return -1;
  }
  (void)fcntl(srvfd, F_SETFD, FD_CLOEXEC);

  if (setsockopt(srvfd, SOL_SOCKET, SO_REUSEADDR, &reuse, sizeof(reuse)) < 0) {
    LOG_PERROR("setsockopt(SO_REUSEADDR)");
    close(srvfd);
    return -1;
  }

  wkal_elfldr_init_loopback_addr(&srvaddr, port);
  int bound = 0;
  for (int attempt = 0; attempt < 8 && !g_stop; attempt++) {
    if (bind(srvfd, (struct sockaddr *)&srvaddr, sizeof(srvaddr)) == 0) {
      bound = 1;
      break;
    }
    if (errno != EADDRINUSE) {
      break;
    }
    usleep(250000);
  }
  if (!bound) {
    LOG_PERROR("bind(127.0.0.1:9021)");
    close(srvfd);
    return -1;
  }

  if (listen(srvfd, 16) != 0) {
    LOG_PERROR("listen");
    close(srvfd);
    return -1;
  }

  LOG_PUTS("elfldr-loopback: listening on 127.0.0.1:9021 (HTTP disabled)");

  while (!g_stop) {
    socklen = sizeof(cliaddr);
    int connfd = accept(srvfd, (struct sockaddr *)&cliaddr, &socklen);
    if (connfd < 0) {
      if (errno == EINTR || errno == ECONNABORTED || errno == ECONNRESET ||
          errno == EAGAIN || errno == EWOULDBLOCK) {
        continue;
      }
      LOG_PERROR("accept");
      break;
    }

    configure_client_socket(connfd);
    wkal_elfldr_handle_connection(connfd, &ps5_elfldr_ops);
    close(connfd);
  }

  close(srvfd);
  return 0;
}

int main(void) {
  if (elfldr_raise_privileges(getpid()) != 0) {
    LOG_PUTS("elfldr-loopback: unable to raise privileges");
    return 1;
  }
  if (enable_debug_mode() != 0) {
    LOG_PUTS("elfldr-loopback: warning: enable_debug_mode failed");
  }

  if (chdir("/") != 0) {
    LOG_PERROR("chdir");
    return 1;
  }

  syscall(SYS_setsid);
  if (stop_previous_elfldr() != 0) {
    LOG_PUTS("elfldr-loopback: previous elfldr.elf could not be stopped");
    return 1;
  }

  syscall(SYS_thr_set_name, -1, "elfldr.elf");
  signal(SIGCHLD, SIG_IGN);
  signal(SIGPIPE, SIG_IGN);
  signal(SIGHUP, SIG_IGN);

  struct sigaction sa;
  memset(&sa, 0, sizeof(sa));
  sa.sa_handler = on_sigterm;
  sigemptyset(&sa.sa_mask);
  sa.sa_flags = 0; /* Do not set SA_RESTART so SIGTERM/SIGINT wakes accept(). */
  (void)sigaction(SIGTERM, &sa, NULL);
  (void)sigaction(SIGINT, &sa, NULL);

  while (!g_stop) {
    (void)serve_loopback(WKAL_ELFLDR_PORT);
    if (!g_stop) {
      sleep(3);
    }
  }

  return 0;
}
