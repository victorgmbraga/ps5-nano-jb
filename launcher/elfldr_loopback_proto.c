// SPDX-License-Identifier: GPL-3.0-or-later
/*
 * Protocol parsing, bounded payload reading, and request dispatch for the
 * hardened loopback-only ELF loader (127.0.0.1:9021).
 *
 * Host-testable on Linux and linked into elfldr-loopback.elf on PS5.
 */

#include <arpa/inet.h>
#include <elf.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <poll.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <time.h>
#include <unistd.h>

#include "elfldr_loopback.h"

/* Matches PS4/PS5 SELF header layout in third_party/ps5-elfldr/selfldr.c. */
typedef struct {
  uint32_t magic;
  uint8_t version;
  uint8_t mode;
  uint8_t endian;
  uint8_t attrs;
  uint32_t key_type;
  uint16_t header_size;
  uint16_t meta_size;
  uint64_t file_size;
  uint16_t num_entries;
  uint16_t flags;
} wkal_self_head_t;

static __attribute__((format(printf, 2, 3))) void
proto_logf(const wkal_elfldr_ops_t *ops, const char *fmt, ...) {
  char buf[256];
  va_list ap;

  if (!ops || !ops->log_msg) {
    return;
  }

  va_start(ap, fmt);
  vsnprintf(buf, sizeof(buf), fmt, ap);
  va_end(ap);
  ops->log_msg(buf);
}

static void write_err(int fd, const char *msg) {
  if (fd < 0 || !msg) {
    return;
  }
  size_t len = strlen(msg);
  size_t off = 0;
  while (off < len) {
    ssize_t n = write(fd, msg + off, len - off);
    if (n < 0) {
      if (errno == EINTR) {
        continue;
      }
      return;
    }
    if (n == 0) {
      return;
    }
    off += (size_t)n;
  }
}

static int64_t monotonic_ms(void) {
  struct timespec ts;
  if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) {
    return 0;
  }
  return (int64_t)ts.tv_sec * 1000 + (int64_t)(ts.tv_nsec / 1000000L);
}

static int wait_fd_readable(int fd, int64_t deadline_ms,
                            const wkal_elfldr_ops_t *ops) {
  for (;;) {
    if (ops && ops->should_stop && ops->should_stop()) {
      errno = EINTR;
      return -1;
    }
    int64_t now = monotonic_ms();
    int64_t rem = deadline_ms - now;
    if (rem <= 0) {
      errno = ETIMEDOUT;
      return -1;
    }
    int timeout_ms = (rem > (int64_t)INT_MAX) ? INT_MAX : (int)rem;
    if (ops && ops->should_stop && timeout_ms > 500) {
      timeout_ms = 500;
    }
    struct pollfd pfd;
    pfd.fd = fd;
    pfd.events = POLLIN;
    pfd.revents = 0;
    int r = poll(&pfd, 1, timeout_ms);
    if (r < 0) {
      if (errno == EINTR) {
        continue;
      }
      return -1;
    }
    if (r == 0) {
      if (ops && ops->should_stop) {
        continue;
      }
      errno = ETIMEDOUT;
      return -1;
    }
    return 0;
  }
}

static int recv_exact_deadline(int fd, void *buf, size_t len,
                               int64_t deadline_ms,
                               const wkal_elfldr_ops_t *ops) {
  uint8_t *p = (uint8_t *)buf;
  size_t off = 0;

  while (off < len) {
    if (wait_fd_readable(fd, deadline_ms, ops) != 0) {
      return -1;
    }
    ssize_t n = recv(fd, p + off, len - off, 0);
    if (n < 0) {
      if (errno == EINTR) {
        continue;
      }
      return -1;
    }
    if (n == 0) {
      errno = ECONNRESET;
      return -1;
    }
    off += (size_t)n;
  }
  return 0;
}

static uint32_t read_u32_le(const uint8_t b[4]) {
  return (uint32_t)b[0] |
         ((uint32_t)b[1] << 8) |
         ((uint32_t)b[2] << 16) |
         ((uint32_t)b[3] << 24);
}

wkal_elfldr_kind_t wkal_elfldr_classify_magic(uint32_t magic) {
  switch (magic) {
    case WKAL_ELFLDR_MAGIC_ELF:
      return WKAL_ELFLDR_KIND_ELF;
    case WKAL_ELFLDR_MAGIC_PS4_SELF:
      return WKAL_ELFLDR_KIND_PS4_SELF;
    case WKAL_ELFLDR_MAGIC_PS5_SELF:
      return WKAL_ELFLDR_KIND_PS5_SELF;
    case WKAL_ELFLDR_MAGIC_URI_FILE:
      return WKAL_ELFLDR_KIND_URI_FILE;
    case WKAL_ELFLDR_MAGIC_URI_HTTP:
    case WKAL_ELFLDR_MAGIC_HTTP_GET:
    case WKAL_ELFLDR_MAGIC_HTTP_POST:
    case WKAL_ELFLDR_MAGIC_HTTP_HEAD:
    case WKAL_ELFLDR_MAGIC_HTTP_PUT:
    case WKAL_ELFLDR_MAGIC_HTTP_DELE:
    case WKAL_ELFLDR_MAGIC_HTTP_OPTI:
    case WKAL_ELFLDR_MAGIC_HTTP_PATC:
    case WKAL_ELFLDR_MAGIC_HTTP_CAPS:
      return WKAL_ELFLDR_KIND_REJECTED_HTTP;
    default:
      return WKAL_ELFLDR_KIND_UNKNOWN;
  }
}

void wkal_elfldr_init_loopback_addr(struct sockaddr_in *addr, uint16_t port) {
  if (!addr) {
    return;
  }
  memset(addr, 0, sizeof(*addr));
  addr->sin_family = AF_INET;
  addr->sin_addr.s_addr = htonl(INADDR_LOOPBACK);
  addr->sin_port = htons(port);
#if defined(__FreeBSD__) || defined(__DragonFly__) || \
    defined(__APPLE__) || defined(__PROSPERO__)
  addr->sin_len = sizeof(*addr);
#endif
}

static int hexval(char c) {
  if (c >= '0' && c <= '9') {
    return c - '0';
  }
  if (c >= 'a' && c <= 'f') {
    return c - 'a' + 10;
  }
  if (c >= 'A' && c <= 'F') {
    return c - 'A' + 10;
  }
  return -1;
}

static char *uri_decode_checked(const char *src, size_t len) {
  char *out = (char *)malloc(len + 1);
  if (!out) {
    return NULL;
  }

  size_t dst = 0;
  for (size_t i = 0; i < len; i++) {
    if (src[i] == '\0') {
      free(out);
      return NULL;
    }
    if (src[i] == '%' && i + 2 < len) {
      int hi = hexval(src[i + 1]);
      int lo = hexval(src[i + 2]);
      if (hi >= 0 && lo >= 0) {
        unsigned char decoded = (unsigned char)((hi << 4) | lo);
        if (decoded == '\0') {
          free(out);
          return NULL;
        }
        out[dst++] = (char)decoded;
        i += 2;
        continue;
      }
    }
    out[dst++] = src[i];
  }
  out[dst] = '\0';
  return out;
}

static int extract_query_param(const char *query,
                               const char *name,
                               char **out_val) {
  *out_val = NULL;
  if (!query || query[0] != '?') {
    return 0;
  }
  const char *q = query + 1;
  size_t name_len = strlen(name);

  while (*q && *q != '#') {
    const char *end = q;
    while (*end && *end != '&' && *end != '#') {
      end++;
    }
    if ((size_t)(end - q) > name_len &&
        strncmp(q, name, name_len) == 0 &&
        q[name_len] == '=') {
      const char *val_start = q + name_len + 1;
      char *decoded = uri_decode_checked(val_start, (size_t)(end - val_start));
      if (!decoded) {
        return -1;
      }
      *out_val = decoded;
      return 1;
    }
    q = (*end == '&') ? (end + 1) : end;
  }
  return 0;
}

int wkal_elfldr_parse_file_uri(const char *uri,
                               char **out_path,
                               char **out_filename,
                               char **out_args,
                               int *out_pipe) {
  if (!uri || !out_path || !out_filename || !out_args || !out_pipe) {
    return -1;
  }
  *out_path = NULL;
  *out_filename = NULL;
  *out_args = NULL;
  *out_pipe = 1;

  if (strncmp(uri, "file:/", 6) != 0) {
    return -1;
  }

  const char *raw_path = uri + 5; /* points at first '/' */
  if (raw_path[0] == '/' && raw_path[1] == '/') {
    /* file:///path -> /path; reject authority forms like file://host/path. */
    if (raw_path[2] != '/') {
      return -1;
    }
    while (raw_path[1] == '/') {
      raw_path++;
    }
  }

  const char *path_end = raw_path;
  while (*path_end && *path_end != '?' && *path_end != '#') {
    path_end++;
  }
  if (path_end == raw_path) {
    return -1;
  }

  char *path = uri_decode_checked(raw_path, (size_t)(path_end - raw_path));
  if (!path) {
    return -1;
  }

  /* Normalize multiple leading slashes after decoding as well, and require a
   * non-root absolute path. */
  if (path[0] != '/') {
    free(path);
    return -1;
  }
  size_t slash_skip = 0;
  while (path[slash_skip] == '/' && path[slash_skip + 1] == '/') {
    slash_skip++;
  }
  if (slash_skip > 0) {
    memmove(path, path + slash_skip, strlen(path + slash_skip) + 1);
  }
  if (path[1] == '\0') {
    free(path);
    return -1;
  }

  const char *base = strrchr(path, '/');
  base = (base && base[1] != '\0') ? (base + 1) : "payload.elf";
  char *filename = strdup(base);
  if (!filename) {
    free(path);
    return -1;
  }

  char *args = NULL;
  int args_rc = (*path_end == '?') ? extract_query_param(path_end, "args", &args) : 0;
  if (args_rc < 0) {
    free(filename);
    free(path);
    return -1;
  }
  if (!args) {
    args = strdup("");
    if (!args) {
      free(filename);
      free(path);
      return -1;
    }
  }

  char *pipe_val = NULL;
  int pipe_rc = (*path_end == '?') ? extract_query_param(path_end, "pipe", &pipe_val) : 0;
  if (pipe_rc < 0) {
    free(args);
    free(filename);
    free(path);
    return -1;
  }
  int pipe_enabled = 1;
  if (pipe_val) {
    if (strcmp(pipe_val, "0") == 0 ||
        strcasecmp(pipe_val, "false") == 0 ||
        strcasecmp(pipe_val, "no") == 0) {
      pipe_enabled = 0;
    }
    free(pipe_val);
  }

  *out_path = path;
  *out_filename = filename;
  *out_args = args;
  *out_pipe = pipe_enabled;
  return 0;
}

static char *decode_escaped_arg(const char *s) {
  size_t length = strlen(s);
  char *arg = (char *)malloc(length + 1);
  if (!arg) {
    return NULL;
  }
  size_t off = 0;
  int escape = 0;

  for (size_t i = 0; i < length; i++) {
    if (s[i] == '\\' && !escape) {
      escape = 1;
    } else {
      arg[off++] = s[i];
      escape = 0;
    }
  }
  arg[off] = '\0';
  return arg;
}

int wkal_elfldr_split_args(const char *args, char **argv_out, size_t max_args) {
  if (!argv_out || max_args == 0) {
    return 0;
  }
  memset(argv_out, 0, max_args * sizeof(char *));
  if (!args || args[0] == '\0') {
    return 0;
  }

  char *buf = strdup(args);
  if (!buf) {
    return -1;
  }
  size_t len = strlen(buf);
  int escape = 0;
  int in_token = 0;
  size_t argc = 0;

  for (size_t i = 0; i < len; i++) {
    if (escape) {
      escape = 0;
      continue;
    }
    if (buf[i] == ' ') {
      buf[i] = '\0';
      in_token = 0;
      if (argc >= max_args) {
        break;
      }
      continue;
    }
    if (!in_token) {
      if (argc >= max_args) {
        break;
      }
      argv_out[argc++] = buf + i;
      in_token = 1;
    }
    if (buf[i] == '\\') {
      escape = 1;
    }
  }

  for (size_t i = 0; i < argc; i++) {
    char *decoded = decode_escaped_arg(argv_out[i]);
    if (!decoded) {
      for (size_t j = 0; j < i; j++) {
        free(argv_out[j]);
        argv_out[j] = NULL;
      }
      for (size_t j = i; j < argc; j++) {
        argv_out[j] = NULL;
      }
      free(buf);
      return -1;
    }
    argv_out[i] = decoded;
  }

  free(buf);
  return (int)argc;
}

int wkal_elfldr_read_file(const char *path,
                          size_t max_size,
                          uint8_t **out_buf,
                          size_t *out_size) {
  if (!path || !out_buf || !out_size || max_size == 0) {
    errno = EINVAL;
    return -1;
  }
  *out_buf = NULL;
  *out_size = 0;

  /* Open with O_NONBLOCK so FIFOs or special device files never block the
   * accept loop before fstat() rejects non-regular files. */
  int flags = O_RDONLY | O_NONBLOCK;
#ifdef O_CLOEXEC
  flags |= O_CLOEXEC;
#endif
  int fd = open(path, flags);
  if (fd < 0) {
    return -1;
  }

  struct stat st;
  if (fstat(fd, &st) != 0 || !S_ISREG(st.st_mode)) {
    close(fd);
    errno = EINVAL;
    return -1;
  }
  if (st.st_size <= 0) {
    close(fd);
    errno = EINVAL;
    return -1;
  }
  if ((uint64_t)st.st_size > (uint64_t)max_size) {
    close(fd);
    errno = EFBIG;
    return -1;
  }

  size_t size = (size_t)st.st_size;
  uint8_t *buf = (uint8_t *)malloc(size);
  if (!buf) {
    close(fd);
    return -1;
  }

  size_t off = 0;
  while (off < size) {
    ssize_t n = read(fd, buf + off, size - off);
    if (n < 0) {
      if (errno == EINTR) {
        continue;
      }
      free(buf);
      close(fd);
      return -1;
    }
    if (n == 0) {
      free(buf);
      close(fd);
      errno = EIO;
      return -1;
    }
    off += (size_t)n;
  }

  (void)close(fd);

  *out_buf = buf;
  *out_size = size;
  return 0;
}

static int checked_range_end(uint64_t offset,
                             uint64_t length,
                             size_t max_size,
                             size_t *out_end) {
  if (offset > (uint64_t)max_size || length > (uint64_t)max_size - offset) {
    return -1;
  }
  *out_end = (size_t)(offset + length);
  return 0;
}

static void set_socket_timeouts(int fd, int sec) {
  if (fd < 0) {
    return;
  }
  struct timeval tv;
  tv.tv_sec = sec;
  tv.tv_usec = 0;
  (void)setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
  (void)setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
}

int wkal_elfldr_validate_elf_buf(const uint8_t *buf, size_t len) {
  if (!buf || len < sizeof(Elf64_Ehdr)) {
    return -1;
  }

  Elf64_Ehdr ehdr;
  memcpy(&ehdr, buf, sizeof(ehdr));

  if (ehdr.e_ident[0] != 0x7f || ehdr.e_ident[1] != 'E' ||
      ehdr.e_ident[2] != 'L'  || ehdr.e_ident[3] != 'F' ||
      ehdr.e_ident[EI_CLASS] != ELFCLASS64 ||
      ehdr.e_ident[EI_DATA] != ELFDATA2LSB ||
      (ehdr.e_type != ET_DYN && ehdr.e_type != ET_EXEC) ||
      ehdr.e_machine != EM_X86_64 ||
      ehdr.e_phnum == 0) {
    return -1;
  }

  size_t ph_end = 0;
  uint64_t ph_bytes = (uint64_t)ehdr.e_phnum * (uint64_t)sizeof(Elf64_Phdr);
  if (ehdr.e_phentsize != sizeof(Elf64_Phdr) ||
      ehdr.e_phoff < sizeof(Elf64_Ehdr) ||
      checked_range_end(ehdr.e_phoff, ph_bytes, len, &ph_end) != 0) {
    return -1;
  }

  uint64_t min_vaddr = UINT64_MAX;
  uint64_t max_vaddr = 0;
  int has_load = 0;
  for (uint16_t i = 0; i < ehdr.e_phnum; i++) {
    Elf64_Phdr ph;
    memcpy(&ph, buf + ehdr.e_phoff + (size_t)i * sizeof(ph), sizeof(ph));
    if (ph.p_filesz > 0) {
      size_t end = 0;
      if (checked_range_end(ph.p_offset, ph.p_filesz, len, &end) != 0) {
        return -1;
      }
    }
    if (ph.p_vaddr < min_vaddr) {
      min_vaddr = ph.p_vaddr;
    }
    if (ph.p_memsz > UINT64_MAX - ph.p_vaddr) {
      return -1;
    }
    uint64_t vend = ph.p_vaddr + ph.p_memsz;
    if (vend > max_vaddr) {
      max_vaddr = vend;
    }
    if (ph.p_type == PT_LOAD) {
      if (ph.p_filesz > ph.p_memsz) {
        return -1;
      }
      if (ph.p_memsz > 0) {
        has_load = 1;
      }
    }
  }

  if (!has_load || min_vaddr == UINT64_MAX || max_vaddr <= min_vaddr) {
    return -1;
  }
  uint64_t aligned_min = min_vaddr & ~(uint64_t)0x3fffu;
  if (max_vaddr > UINT64_MAX - 0x3fffu) {
    return -1;
  }
  uint64_t aligned_max = (max_vaddr + 0x3fffu) & ~(uint64_t)0x3fffu;
  uint64_t virt_span = aligned_max - aligned_min;
  if (virt_span == 0 || virt_span > (uint64_t)WKAL_ELFLDR_MAX_VIRTUAL_SIZE) {
    return -1;
  }
  /* elfldr_load() allocates base_mirror of size virt_span and indexes both
   * PT_LOAD segments (base_mirror + p_vaddr) and R_X86_64_RELATIVE relocations
   * (base_mirror + r_offset) without subtracting min_vaddr, regardless of
   * e_type (ET_DYN or ET_EXEC), and enters at base_addr + e_entry. Enforce
   * [0, virt_span) unconditionally. */
  if (max_vaddr > virt_span || ehdr.e_entry >= virt_span) {
    return -1;
  }

  if (ehdr.e_shnum == 0 && ehdr.e_shoff > (uint64_t)len) {
    return -1;
  }

  if (ehdr.e_shnum > 0) {
    size_t sh_end = 0;
    uint64_t sh_bytes = (uint64_t)ehdr.e_shnum * (uint64_t)sizeof(Elf64_Shdr);
    if (ehdr.e_shentsize != sizeof(Elf64_Shdr) ||
        ehdr.e_shoff < sizeof(Elf64_Ehdr) ||
        checked_range_end(ehdr.e_shoff, sh_bytes, len, &sh_end) != 0) {
      return -1;
    }
    for (uint16_t i = 0; i < ehdr.e_shnum; i++) {
      Elf64_Shdr sh;
      memcpy(&sh, buf + ehdr.e_shoff + (size_t)i * sizeof(sh), sizeof(sh));
      if (sh.sh_type == SHT_NOBITS || sh.sh_size == 0) {
        continue;
      }
      size_t end = 0;
      if (checked_range_end(sh.sh_offset, sh.sh_size, len, &end) != 0) {
        return -1;
      }
      if (sh.sh_type == SHT_RELA) {
        size_t nrela = (size_t)(sh.sh_size / sizeof(Elf64_Rela));
        for (size_t j = 0; j < nrela; j++) {
          Elf64_Rela rela;
          memcpy(&rela, buf + sh.sh_offset + j * sizeof(rela), sizeof(rela));
          if ((rela.r_info & 0xffffffffull) == R_X86_64_RELATIVE) {
            if (rela.r_offset > virt_span - sizeof(intptr_t)) {
              return -1;
            }
          }
        }
      }
    }
  }

  return 0;
}

int wkal_elfldr_validate_self_buf(const uint8_t *buf, size_t len) {
  if (!buf || len < sizeof(wkal_self_head_t)) {
    return -1;
  }

  wkal_self_head_t head;
  memcpy(&head, buf, sizeof(head));

  if (head.magic != WKAL_ELFLDR_MAGIC_PS4_SELF &&
      head.magic != WKAL_ELFLDR_MAGIC_PS5_SELF) {
    return -1;
  }
  if (head.file_size < sizeof(wkal_self_head_t) ||
      head.file_size > (uint64_t)len) {
    return -1;
  }
  if ((uint64_t)head.header_size > head.file_size ||
      (uint64_t)head.meta_size > head.file_size - (uint64_t)head.header_size) {
    return -1;
  }
  return 0;
}

static int read_elf_fd_internal(int fd,
                                const uint8_t *prefix,
                                size_t prefix_len,
                                size_t max_size,
                                int64_t deadline_ms,
                                const wkal_elfldr_ops_t *ops,
                                uint8_t **out_buf,
                                size_t *out_size) {
  if (fd < 0 || !out_buf || !out_size || max_size < sizeof(Elf64_Ehdr) ||
      prefix_len > sizeof(Elf64_Ehdr)) {
    errno = EINVAL;
    return -1;
  }
  *out_buf = NULL;
  *out_size = 0;

  Elf64_Ehdr ehdr;
  if (prefix_len > 0) {
    memcpy(&ehdr, prefix, prefix_len);
  }
  if (prefix_len < sizeof(ehdr) &&
      recv_exact_deadline(fd, (uint8_t *)&ehdr + prefix_len,
                          sizeof(ehdr) - prefix_len, deadline_ms, ops) != 0) {
    return -1;
  }

  if (ehdr.e_ident[0] != 0x7f || ehdr.e_ident[1] != 'E' ||
      ehdr.e_ident[2] != 'L'  || ehdr.e_ident[3] != 'F' ||
      ehdr.e_ident[EI_CLASS] != ELFCLASS64 ||
      ehdr.e_ident[EI_DATA] != ELFDATA2LSB ||
      (ehdr.e_type != ET_DYN && ehdr.e_type != ET_EXEC) ||
      ehdr.e_machine != EM_X86_64 ||
      ehdr.e_phnum == 0) {
    errno = ENOEXEC;
    return -1;
  }

  if (ehdr.e_phnum > 0 && ehdr.e_phentsize != sizeof(Elf64_Phdr)) {
    errno = ENOEXEC;
    return -1;
  }
  if (ehdr.e_shnum > 0 && ehdr.e_shentsize != sizeof(Elf64_Shdr)) {
    errno = ENOEXEC;
    return -1;
  }

  size_t initial_size = sizeof(Elf64_Ehdr);
  if (ehdr.e_phnum > 0) {
    size_t ph_end = 0;
    uint64_t ph_bytes = (uint64_t)ehdr.e_phnum * (uint64_t)sizeof(Elf64_Phdr);
    if (ehdr.e_phoff < sizeof(Elf64_Ehdr) ||
        checked_range_end(ehdr.e_phoff, ph_bytes, max_size, &ph_end) != 0) {
      errno = ENOEXEC;
      return -1;
    }
    if (ph_end > initial_size) {
      initial_size = ph_end;
    }
  }
  if (ehdr.e_shnum == 0 && ehdr.e_shoff > (uint64_t)max_size) {
    errno = ENOEXEC;
    return -1;
  }
  if (ehdr.e_shnum > 0) {
    size_t sh_end = 0;
    uint64_t sh_bytes = (uint64_t)ehdr.e_shnum * (uint64_t)sizeof(Elf64_Shdr);
    if (ehdr.e_shoff < sizeof(Elf64_Ehdr) ||
        checked_range_end(ehdr.e_shoff, sh_bytes, max_size, &sh_end) != 0) {
      errno = ENOEXEC;
      return -1;
    }
    if (sh_end > initial_size) {
      initial_size = sh_end;
    }
  }

  uint8_t *buf = (uint8_t *)malloc(initial_size);
  if (!buf) {
    return -1;
  }

  memcpy(buf, &ehdr, sizeof(ehdr));
  if (initial_size > sizeof(ehdr)) {
    if (recv_exact_deadline(fd, buf + sizeof(ehdr), initial_size - sizeof(ehdr),
                            deadline_ms, ops) != 0) {
      free(buf);
      return -1;
    }
  }

  size_t total_end = initial_size;

  if (ehdr.e_phnum > 0) {
    for (uint16_t i = 0; i < ehdr.e_phnum; i++) {
      Elf64_Phdr ph;
      memcpy(&ph, buf + ehdr.e_phoff + (size_t)i * sizeof(ph), sizeof(ph));
      if (ph.p_filesz == 0) {
        continue;
      }
      size_t end = 0;
      if (checked_range_end(ph.p_offset, ph.p_filesz, max_size, &end) != 0) {
        free(buf);
        errno = ENOEXEC;
        return -1;
      }
      if (end > total_end) {
        total_end = end;
      }
    }
  }

  if (ehdr.e_shnum > 0) {
    for (uint16_t i = 0; i < ehdr.e_shnum; i++) {
      Elf64_Shdr sh;
      memcpy(&sh, buf + ehdr.e_shoff + (size_t)i * sizeof(sh), sizeof(sh));
      if (sh.sh_type == SHT_NOBITS || sh.sh_size == 0) {
        continue;
      }
      size_t end = 0;
      if (checked_range_end(sh.sh_offset, sh.sh_size, max_size, &end) != 0) {
        free(buf);
        errno = ENOEXEC;
        return -1;
      }
      if (end > total_end) {
        total_end = end;
      }
    }
  }

  if (total_end > initial_size) {
    uint8_t *grown = (uint8_t *)realloc(buf, total_end);
    if (!grown) {
      free(buf);
      return -1;
    }
    buf = grown;
    if (recv_exact_deadline(fd, buf + initial_size, total_end - initial_size,
                            deadline_ms, ops) != 0) {
      free(buf);
      return -1;
    }
  }

  *out_buf = buf;
  *out_size = total_end;
  return 0;
}

int wkal_elfldr_read_elf_fd(int fd,
                            size_t max_size,
                            uint8_t **out_buf,
                            size_t *out_size) {
  int64_t deadline = monotonic_ms() + (int64_t)WKAL_ELFLDR_PAYLOAD_TIMEOUT_SEC * 1000;
  return read_elf_fd_internal(fd, NULL, 0, max_size, deadline, NULL,
                              out_buf, out_size);
}

static int read_self_fd_internal(int fd,
                                 const uint8_t *prefix,
                                 size_t prefix_len,
                                 size_t max_size,
                                 int64_t deadline_ms,
                                 const wkal_elfldr_ops_t *ops,
                                 uint8_t **out_buf,
                                 size_t *out_size) {
  if (fd < 0 || !out_buf || !out_size || max_size < sizeof(wkal_self_head_t) ||
      prefix_len > sizeof(wkal_self_head_t)) {
    errno = EINVAL;
    return -1;
  }
  *out_buf = NULL;
  *out_size = 0;

  wkal_self_head_t head;
  if (prefix_len > 0) {
    memcpy(&head, prefix, prefix_len);
  }
  if (prefix_len < sizeof(head) &&
      recv_exact_deadline(fd, (uint8_t *)&head + prefix_len,
                          sizeof(head) - prefix_len, deadline_ms, ops) != 0) {
    return -1;
  }

  if (head.magic != WKAL_ELFLDR_MAGIC_PS4_SELF &&
      head.magic != WKAL_ELFLDR_MAGIC_PS5_SELF) {
    errno = ENOEXEC;
    return -1;
  }
  if (head.file_size < sizeof(head) || head.file_size > (uint64_t)max_size) {
    errno = EFBIG;
    return -1;
  }
  if ((uint64_t)head.header_size > head.file_size ||
      (uint64_t)head.meta_size > head.file_size - (uint64_t)head.header_size) {
    errno = ENOEXEC;
    return -1;
  }

  size_t size = (size_t)head.file_size;
  uint8_t *buf = (uint8_t *)malloc(size);
  if (!buf) {
    return -1;
  }

  memcpy(buf, &head, sizeof(head));
  if (size > sizeof(head)) {
    if (recv_exact_deadline(fd, buf + sizeof(head), size - sizeof(head),
                            deadline_ms, ops) != 0) {
      free(buf);
      return -1;
    }
  }

  *out_buf = buf;
  *out_size = size;
  return 0;
}

int wkal_elfldr_read_self_fd(int fd,
                             size_t max_size,
                             uint8_t **out_buf,
                             size_t *out_size) {
  int64_t deadline = monotonic_ms() + (int64_t)WKAL_ELFLDR_PAYLOAD_TIMEOUT_SEC * 1000;
  return read_self_fd_internal(fd, NULL, 0, max_size, deadline, NULL,
                               out_buf, out_size);
}

static int read_uri_line(int fd, const uint8_t *prefix, size_t prefix_len,
                         char *out, size_t cap, int64_t deadline_ms,
                         const wkal_elfldr_ops_t *ops) {
  if (!out || cap < 2 || prefix_len >= cap) {
    return -1;
  }

  size_t i = 0;
  for (size_t k = 0; k < prefix_len; k++) {
    unsigned char uc = prefix[k];
    if (uc < 0x20u || uc == 0x7fu) {
      return -1;
    }
    out[i++] = (char)uc;
  }

  int saw_cr = 0;
  while (i + 1 < cap) {
    if (wait_fd_readable(fd, deadline_ms, ops) != 0) {
      return -1;
    }
    char c = 0;
    ssize_t n = read(fd, &c, 1);
    if (n < 0) {
      if (errno == EINTR) {
        continue;
      }
      return -1;
    }
    if (n == 0 || c == '\n') {
      if (i == 0) {
        return -1;
      }
      out[i] = '\0';
      return 0;
    }
    if (saw_cr) {
      /* Reject stray CR not immediately followed by LF/EOF. */
      return -1;
    }
    if (c == '\r') {
      saw_cr = 1;
      continue;
    }
    unsigned char uc = (unsigned char)c;
    if (uc < 0x20u || uc == 0x7fu) {
      return -1;
    }
    out[i++] = c;
  }
  return -1;
}

void wkal_elfldr_handle_connection(int fd, const wkal_elfldr_ops_t *ops) {
  if (fd < 0 || !ops) {
    return;
  }

  int64_t start_ms = monotonic_ms();
  int64_t header_deadline = start_ms + (int64_t)WKAL_ELFLDR_IO_TIMEOUT_SEC * 1000;
  int64_t payload_deadline = start_ms + (int64_t)WKAL_ELFLDR_PAYLOAD_TIMEOUT_SEC * 1000;

  uint8_t magic_bytes[4];
  if (recv_exact_deadline(fd, magic_bytes, sizeof(magic_bytes),
                          header_deadline, ops) != 0) {
    proto_logf(ops, "elfldr-loopback: failed to read payload magic");
    write_err(fd, "[elfldr.elf] Unknown payload format\r\n");
    return;
  }

  uint32_t magic = read_u32_le(magic_bytes);
  wkal_elfldr_kind_t kind = wkal_elfldr_classify_magic(magic);

  if (kind == WKAL_ELFLDR_KIND_REJECTED_HTTP) {
    proto_logf(ops, "elfldr-loopback: rejected HTTP/remote request on 127.0.0.1:9021");
    write_err(fd, "[elfldr.elf] HTTP and remote URIs are disabled\r\n");
    return;
  }
  if (kind == WKAL_ELFLDR_KIND_UNKNOWN) {
    proto_logf(ops, "elfldr-loopback: unknown magic 0x%08x", magic);
    write_err(fd, "[elfldr.elf] Unknown payload format\r\n");
    return;
  }

  uint8_t *buf = NULL;
  size_t len = 0;
  char *filename = NULL;
  char *args = NULL;
  int pipe_enabled = 1;

  if (kind == WKAL_ELFLDR_KIND_URI_FILE) {
    char uri[WKAL_ELFLDR_MAX_URI_LEN + 1];
    char *path = NULL;
    if (read_uri_line(fd, magic_bytes, sizeof(magic_bytes), uri, sizeof(uri),
                      header_deadline, ops) != 0 ||
        wkal_elfldr_parse_file_uri(uri, &path, &filename, &args, &pipe_enabled) != 0 ||
        wkal_elfldr_read_file(path, WKAL_ELFLDR_MAX_PAYLOAD_SIZE, &buf, &len) != 0) {
      free(path);
      free(filename);
      free(args);
      proto_logf(ops, "elfldr-loopback: failed to read file URI payload");
      write_err(fd, "[elfldr.elf] Error reading file URI payload\r\n");
      return;
    }
    free(path);
  } else if (kind == WKAL_ELFLDR_KIND_ELF) {
    if (read_elf_fd_internal(fd, magic_bytes, sizeof(magic_bytes),
                             WKAL_ELFLDR_MAX_PAYLOAD_SIZE, payload_deadline,
                             ops, &buf, &len) != 0) {
      proto_logf(ops, "elfldr-loopback: failed to read ELF payload");
      write_err(fd, "[elfldr.elf] Error reading ELF payload\r\n");
      return;
    }
    filename = strdup("payload.elf");
    args = strdup("");
  } else {
    if (read_self_fd_internal(fd, magic_bytes, sizeof(magic_bytes),
                              WKAL_ELFLDR_MAX_PAYLOAD_SIZE, payload_deadline,
                              ops, &buf, &len) != 0) {
      proto_logf(ops, "elfldr-loopback: failed to read SELF payload");
      write_err(fd, "[elfldr.elf] Error reading SELF payload\r\n");
      return;
    }
    filename = strdup("payload.self");
    args = strdup("");
  }

  if (!filename || !args || !buf || len < 4) {
    free(filename);
    free(args);
    free(buf);
    write_err(fd, "[elfldr.elf] Error preparing payload\r\n");
    return;
  }

  uint32_t payload_magic = read_u32_le(buf);
  wkal_elfldr_kind_t payload_kind = wkal_elfldr_classify_magic(payload_magic);

  char *argv[WKAL_ELFLDR_MAX_ARGS + 2];
  memset(argv, 0, sizeof(argv));
  argv[0] = filename;

  int argc = wkal_elfldr_split_args(args, argv + 1, WKAL_ELFLDR_MAX_ARGS);
  if (argc < 0) {
    free(filename);
    free(args);
    free(buf);
    write_err(fd, "[elfldr.elf] Error parsing arguments\r\n");
    return;
  }

  int stdio_fd = pipe_enabled ? fd : -1;
  pid_t pid = -1;
  int cleared_timeouts = 0;

  if (payload_kind == WKAL_ELFLDR_KIND_ELF) {
    if (wkal_elfldr_validate_elf_buf(buf, len) != 0) {
      proto_logf(ops, "elfldr-loopback: ELF failed bounds validation (%s)", filename);
    } else if (ops->sanity_check && ops->sanity_check(buf, len) != 0) {
      proto_logf(ops, "elfldr-loopback: ELF failed sanity check (%s)", filename);
    } else if (ops->spawn_elf) {
      /* Clear request-phase timeouts only after validation succeeds and right
       * before duplicating the socket into the child's stdio. */
      if (stdio_fd >= 0) {
        set_socket_timeouts(stdio_fd, 0);
        cleared_timeouts = 1;
      }
      pid = ops->spawn_elf(stdio_fd, argv, buf, len);
    }
  } else if (payload_kind == WKAL_ELFLDR_KIND_PS4_SELF ||
             payload_kind == WKAL_ELFLDR_KIND_PS5_SELF) {
    if (wkal_elfldr_validate_self_buf(buf, len) != 0) {
      proto_logf(ops, "elfldr-loopback: SELF failed bounds validation (%s)", filename);
    } else if (ops->spawn_self) {
      if (stdio_fd >= 0) {
        set_socket_timeouts(stdio_fd, 0);
        cleared_timeouts = 1;
      }
      pid = ops->spawn_self(stdio_fd, argv, buf, len);
    }
  } else {
    proto_logf(ops, "elfldr-loopback: unsupported payload file format (%s)", filename);
  }

  if (pid <= 0) {
    if (cleared_timeouts) {
      set_socket_timeouts(fd, WKAL_ELFLDR_IO_TIMEOUT_SEC);
    }
    write_err(fd, "[elfldr.elf] Error spawning payload\r\n");
  }

  for (int i = 1; i <= argc; i++) {
    free(argv[i]);
  }
  free(filename);
  free(args);
  free(buf);
}
