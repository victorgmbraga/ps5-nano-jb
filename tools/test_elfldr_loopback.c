/* Host unit tests for launcher/elfldr_loopback_proto.c. */

#include <arpa/inet.h>
#include <assert.h>
#include <elf.h>
#include <netinet/in.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <sys/wait.h>
#include <unistd.h>

#include "elfldr_loopback.h"

typedef struct {
  int elf_spawns;
  int self_spawns;
  int last_stdio_fd;
  int last_rcvtimeo_cleared;
  int last_sndtimeo_cleared;
  char last_argv[8][64];
  int last_argc;
  size_t last_size;
  uint8_t last_tail;
  int fail_sanity;
  int fail_spawn;
  int stop_now;
  int stop_after_polls;
} mock_ctx_t;

static mock_ctx_t g_ctx;

static void reset_ctx(void) {
  memset(&g_ctx, 0, sizeof(g_ctx));
  g_ctx.last_stdio_fd = -999;
}

static int mock_sanity(const uint8_t *elf, size_t elf_size) {
  if (g_ctx.fail_sanity) {
    return -1;
  }
  if (!elf || elf_size < sizeof(Elf64_Ehdr)) {
    return -1;
  }
  if (elf[0] != 0x7f || elf[1] != 'E' || elf[2] != 'L' || elf[3] != 'F') {
    return -1;
  }
  return 0;
}

static void record_argv(char *const argv[]) {
  g_ctx.last_argc = 0;
  for (int i = 0; argv && argv[i] && i < 8; i++) {
    snprintf(g_ctx.last_argv[i], sizeof(g_ctx.last_argv[i]), "%s", argv[i]);
    g_ctx.last_argc++;
  }
}

static void record_stdio_timeouts(int fd) {
  g_ctx.last_rcvtimeo_cleared = 0;
  g_ctx.last_sndtimeo_cleared = 0;
  if (fd < 0) {
    return;
  }
  struct timeval tv;
  socklen_t len = sizeof(tv);
  memset(&tv, 0xff, sizeof(tv));
  if (getsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, &len) == 0 &&
      tv.tv_sec == 0 && tv.tv_usec == 0) {
    g_ctx.last_rcvtimeo_cleared = 1;
  }
  len = sizeof(tv);
  memset(&tv, 0xff, sizeof(tv));
  if (getsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, &len) == 0 &&
      tv.tv_sec == 0 && tv.tv_usec == 0) {
    g_ctx.last_sndtimeo_cleared = 1;
  }
}

static pid_t mock_spawn_elf(int stdio_fd, char *const argv[],
                            const uint8_t *elf, size_t elf_size) {
  if (g_ctx.fail_spawn) {
    return -1;
  }
  g_ctx.elf_spawns++;
  g_ctx.last_stdio_fd = stdio_fd;
  record_stdio_timeouts(stdio_fd);
  g_ctx.last_size = elf_size;
  g_ctx.last_tail = elf_size > 0 ? elf[elf_size - 1] : 0;
  record_argv(argv);
  return 4242;
}

static pid_t mock_spawn_self(int stdio_fd, char *const argv[],
                             uint8_t *self, size_t self_size) {
  if (g_ctx.fail_spawn) {
    return -1;
  }
  g_ctx.self_spawns++;
  g_ctx.last_stdio_fd = stdio_fd;
  record_stdio_timeouts(stdio_fd);
  g_ctx.last_size = self_size;
  g_ctx.last_tail = self_size > 0 ? self[self_size - 1] : 0;
  record_argv(argv);
  return 4343;
}

static void mock_log(const char *msg) {
  (void)msg;
}

static int mock_should_stop(void) {
  if (g_ctx.stop_after_polls > 0) {
    if (--g_ctx.stop_after_polls == 0) {
      g_ctx.stop_now = 1;
    }
  }
  return g_ctx.stop_now;
}

static const wkal_elfldr_ops_t mock_ops = {
    .sanity_check = mock_sanity,
    .spawn_elf = mock_spawn_elf,
    .spawn_self = mock_spawn_self,
    .log_msg = mock_log,
    .should_stop = mock_should_stop,
};

static void send_all(int fd, const void *buf, size_t len) {
  const uint8_t *p = (const uint8_t *)buf;
  size_t off = 0;
  while (off < len) {
    ssize_t n = send(fd, p + off, len - off, 0);
    assert(n > 0);
    off += (size_t)n;
  }
}

static size_t build_elf_shdr_at_end(uint8_t *buf, size_t cap, uint8_t tail) {
  memset(buf, 0, cap);
  size_t phoff = sizeof(Elf64_Ehdr);
  size_t data_off = phoff + sizeof(Elf64_Phdr);
  size_t data_sz = 128;
  size_t shoff = data_off + data_sz;
  size_t total = shoff + sizeof(Elf64_Shdr);
  assert(total <= cap);

  Elf64_Ehdr *eh = (Elf64_Ehdr *)buf;
  eh->e_ident[0] = 0x7f;
  eh->e_ident[1] = 'E';
  eh->e_ident[2] = 'L';
  eh->e_ident[3] = 'F';
  eh->e_ident[EI_CLASS] = ELFCLASS64;
  eh->e_ident[EI_DATA] = ELFDATA2LSB;
  eh->e_type = ET_DYN;
  eh->e_machine = EM_X86_64;
  eh->e_phoff = phoff;
  eh->e_phentsize = sizeof(Elf64_Phdr);
  eh->e_phnum = 1;
  eh->e_shoff = shoff;
  eh->e_shentsize = sizeof(Elf64_Shdr);
  eh->e_shnum = 1;

  Elf64_Phdr *ph = (Elf64_Phdr *)(buf + phoff);
  ph->p_type = PT_LOAD;
  ph->p_offset = data_off;
  ph->p_filesz = data_sz;
  ph->p_memsz = data_sz;

  memset(buf + data_off, 0x5A, data_sz);

  Elf64_Shdr *sh = (Elf64_Shdr *)(buf + shoff);
  sh->sh_type = SHT_PROGBITS;
  sh->sh_offset = data_off;
  sh->sh_size = data_sz;

  buf[total - 1] = tail;
  return total;
}

static size_t build_elf_section_after_shdr(uint8_t *buf, size_t cap, uint8_t tail) {
  memset(buf, 0, cap);
  size_t phoff = sizeof(Elf64_Ehdr);
  size_t shoff = phoff + sizeof(Elf64_Phdr);
  size_t data_off = shoff + sizeof(Elf64_Shdr);
  size_t data_sz = 96;
  size_t total = data_off + data_sz;
  assert(total <= cap);

  Elf64_Ehdr *eh = (Elf64_Ehdr *)buf;
  eh->e_ident[0] = 0x7f;
  eh->e_ident[1] = 'E';
  eh->e_ident[2] = 'L';
  eh->e_ident[3] = 'F';
  eh->e_ident[EI_CLASS] = ELFCLASS64;
  eh->e_ident[EI_DATA] = ELFDATA2LSB;
  eh->e_type = ET_DYN;
  eh->e_machine = EM_X86_64;
  eh->e_phoff = phoff;
  eh->e_phentsize = sizeof(Elf64_Phdr);
  eh->e_phnum = 1;
  eh->e_shoff = shoff;
  eh->e_shentsize = sizeof(Elf64_Shdr);
  eh->e_shnum = 1;

  Elf64_Phdr *ph = (Elf64_Phdr *)(buf + phoff);
  ph->p_type = PT_LOAD;
  ph->p_offset = data_off;
  ph->p_filesz = data_sz;
  ph->p_memsz = data_sz;

  Elf64_Shdr *sh = (Elf64_Shdr *)(buf + shoff);
  sh->sh_type = SHT_PROGBITS;
  sh->sh_offset = data_off;
  sh->sh_size = data_sz;

  memset(buf + data_off, 0x3C, data_sz);
  buf[total - 1] = tail;
  return total;
}

static size_t build_elf_stripped_phdr_only(uint8_t *buf, size_t cap, uint8_t tail) {
  memset(buf, 0, cap);
  size_t phoff = sizeof(Elf64_Ehdr);
  size_t data_off = phoff + sizeof(Elf64_Phdr);
  size_t data_sz = 144;
  size_t total = data_off + data_sz;
  assert(total <= cap);

  Elf64_Ehdr *eh = (Elf64_Ehdr *)buf;
  eh->e_ident[0] = 0x7f;
  eh->e_ident[1] = 'E';
  eh->e_ident[2] = 'L';
  eh->e_ident[3] = 'F';
  eh->e_ident[EI_CLASS] = ELFCLASS64;
  eh->e_ident[EI_DATA] = ELFDATA2LSB;
  eh->e_type = ET_DYN;
  eh->e_machine = EM_X86_64;
  eh->e_phoff = phoff;
  eh->e_phentsize = sizeof(Elf64_Phdr);
  eh->e_phnum = 1;
  eh->e_shoff = 0;
  eh->e_shnum = 0;

  Elf64_Phdr *ph = (Elf64_Phdr *)(buf + phoff);
  ph->p_type = PT_LOAD;
  ph->p_offset = data_off;
  ph->p_filesz = data_sz;
  ph->p_memsz = data_sz;

  memset(buf + data_off, 0x77, data_sz);
  buf[total - 1] = tail;
  return total;
}

static void test_loopback_addr_and_magic(void) {
  struct sockaddr_in addr;
  wkal_elfldr_init_loopback_addr(&addr, WKAL_ELFLDR_PORT);
  assert(addr.sin_family == AF_INET);
  assert(addr.sin_addr.s_addr == htonl(INADDR_LOOPBACK));
  assert(ntohs(addr.sin_port) == 9021);

  assert(wkal_elfldr_classify_magic(WKAL_ELFLDR_MAGIC_ELF) == WKAL_ELFLDR_KIND_ELF);
  assert(wkal_elfldr_classify_magic(WKAL_ELFLDR_MAGIC_PS4_SELF) == WKAL_ELFLDR_KIND_PS4_SELF);
  assert(wkal_elfldr_classify_magic(WKAL_ELFLDR_MAGIC_PS5_SELF) == WKAL_ELFLDR_KIND_PS5_SELF);
  assert(wkal_elfldr_classify_magic(WKAL_ELFLDR_MAGIC_URI_FILE) == WKAL_ELFLDR_KIND_URI_FILE);

  assert(wkal_elfldr_classify_magic(WKAL_ELFLDR_MAGIC_HTTP_GET) == WKAL_ELFLDR_KIND_REJECTED_HTTP);
  assert(wkal_elfldr_classify_magic(WKAL_ELFLDR_MAGIC_HTTP_POST) == WKAL_ELFLDR_KIND_REJECTED_HTTP);
  assert(wkal_elfldr_classify_magic(WKAL_ELFLDR_MAGIC_HTTP_HEAD) == WKAL_ELFLDR_KIND_REJECTED_HTTP);
  assert(wkal_elfldr_classify_magic(WKAL_ELFLDR_MAGIC_HTTP_PUT) == WKAL_ELFLDR_KIND_REJECTED_HTTP);
  assert(wkal_elfldr_classify_magic(WKAL_ELFLDR_MAGIC_URI_HTTP) == WKAL_ELFLDR_KIND_REJECTED_HTTP);
  assert(wkal_elfldr_classify_magic(0xDEADBEEFu) == WKAL_ELFLDR_KIND_UNKNOWN);
}

static void test_file_uri_and_args(void) {
  char *path = NULL;
  char *filename = NULL;
  char *args = NULL;
  int pipe_enabled = -1;

  assert(wkal_elfldr_parse_file_uri(
             "file:/data/homebrew/PPSA99000/lapy.elf",
             &path, &filename, &args, &pipe_enabled) == 0);
  assert(strcmp(path, "/data/homebrew/PPSA99000/lapy.elf") == 0);
  assert(strcmp(filename, "lapy.elf") == 0);
  assert(strcmp(args, "") == 0);
  assert(pipe_enabled == 1);
  free(path);
  free(filename);
  free(args);

  assert(wkal_elfldr_parse_file_uri(
             "file:///data/my%20app/helper.elf?args=--mode%20fast%20a%5C%20b&pipe=0",
             &path, &filename, &args, &pipe_enabled) == 0);
  assert(strcmp(path, "/data/my app/helper.elf") == 0);
  assert(strcmp(filename, "helper.elf") == 0);
  assert(strcmp(args, "--mode fast a\\ b") == 0);
  assert(pipe_enabled == 0);

  char *argv[8];
  int argc = wkal_elfldr_split_args(args, argv, 8);
  assert(argc == 3);
  assert(strcmp(argv[0], "--mode") == 0);
  assert(strcmp(argv[1], "fast") == 0);
  assert(strcmp(argv[2], "a b") == 0);
  for (int i = 0; i < argc; i++) {
    free(argv[i]);
  }

  /* Leading escaped characters must not drop arguments. */
  argc = wkal_elfldr_split_args("\\ foo \\\\bar baz", argv, 8);
  assert(argc == 3);
  assert(strcmp(argv[0], " foo") == 0);
  assert(strcmp(argv[1], "\\bar") == 0);
  assert(strcmp(argv[2], "baz") == 0);
  for (int i = 0; i < argc; i++) {
    free(argv[i]);
  }

  /* Excess arguments past max_args must still cleanly terminate the last token. */
  char *small_argv[2];
  argc = wkal_elfldr_split_args("one two three four", small_argv, 2);
  assert(argc == 2);
  assert(strcmp(small_argv[0], "one") == 0);
  assert(strcmp(small_argv[1], "two") == 0);
  free(small_argv[0]);
  free(small_argv[1]);
  free(path);
  free(filename);
  free(args);

  assert(wkal_elfldr_parse_file_uri(
             "file:/data/x.elf?pipe=FALSE",
             &path, &filename, &args, &pipe_enabled) == 0);
  assert(pipe_enabled == 0);
  free(path);
  free(filename);
  free(args);

  /* Query-like parameters inside a #fragment must be ignored. */
  assert(wkal_elfldr_parse_file_uri(
             "file:/data/x.elf#frag?args=evil&pipe=0",
             &path, &filename, &args, &pipe_enabled) == 0);
  assert(strcmp(path, "/data/x.elf") == 0);
  assert(strcmp(args, "") == 0);
  assert(pipe_enabled == 1);
  free(path);
  free(filename);
  free(args);

  /* Rejected URI forms */
  const char *bad_uris[] = {
      "http://127.0.0.1/a.elf",
      "https://example.invalid/a.elf",
      "file:relative.elf",
      "file://remote-host/data/a.elf",
      "file:/",
      "file:///",
      "file:/data/a%00b.elf",
      "file:/data/a.elf?args=foo%00bar",
  };
  for (size_t i = 0; i < sizeof(bad_uris) / sizeof(bad_uris[0]); i++) {
    assert(wkal_elfldr_parse_file_uri(bad_uris[i], &path, &filename, &args, &pipe_enabled) == -1);
    assert(path == NULL && filename == NULL && args == NULL);
  }
}

static void test_socket_elf_and_self(void) {
  uint8_t elf[512];

  /* 1. Raw ELF with shdr at end, sent without closing client fd (pipe=1).
   *    Pre-set 15s socket timeouts and verify they are cleared before spawn
   *    so the child's duplicated stdio socket does not inherit them. */
  reset_ctx();
  size_t len = build_elf_shdr_at_end(elf, sizeof(elf), 0xE1);
  int sv[2];
  assert(socketpair(AF_UNIX, SOCK_STREAM, 0, sv) == 0);
  struct timeval tv;
  tv.tv_sec = WKAL_ELFLDR_IO_TIMEOUT_SEC;
  tv.tv_usec = 0;
  assert(setsockopt(sv[0], SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv)) == 0);
  assert(setsockopt(sv[0], SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv)) == 0);
  send_all(sv[1], elf, len);
  wkal_elfldr_handle_connection(sv[0], &mock_ops);
  close(sv[0]);
  close(sv[1]);
  assert(g_ctx.elf_spawns == 1);
  assert(g_ctx.last_size == len);
  assert(g_ctx.last_tail == 0xE1);
  assert(g_ctx.last_argc == 1);
  assert(strcmp(g_ctx.last_argv[0], "payload.elf") == 0);
  assert(g_ctx.last_stdio_fd >= 0);
  assert(g_ctx.last_rcvtimeo_cleared == 1);
  assert(g_ctx.last_sndtimeo_cleared == 1);

  /* 2. Raw ELF with section data after shdr */
  reset_ctx();
  len = build_elf_section_after_shdr(elf, sizeof(elf), 0xE2);
  assert(socketpair(AF_UNIX, SOCK_STREAM, 0, sv) == 0);
  send_all(sv[1], elf, len);
  wkal_elfldr_handle_connection(sv[0], &mock_ops);
  close(sv[0]);
  close(sv[1]);
  assert(g_ctx.elf_spawns == 1);
  assert(g_ctx.last_size == len);
  assert(g_ctx.last_tail == 0xE2);

  /* 3. Stripped ELF (e_shnum=0, phdr only) */
  reset_ctx();
  len = build_elf_stripped_phdr_only(elf, sizeof(elf), 0xE3);
  assert(socketpair(AF_UNIX, SOCK_STREAM, 0, sv) == 0);
  send_all(sv[1], elf, len);
  wkal_elfldr_handle_connection(sv[0], &mock_ops);
  close(sv[0]);
  close(sv[1]);
  assert(g_ctx.elf_spawns == 1);
  assert(g_ctx.last_size == len);
  assert(g_ctx.last_tail == 0xE3);

  /* 4. Raw PS5 SELF */
  reset_ctx();
  uint8_t self_buf[128];
  memset(self_buf, 0, sizeof(self_buf));
  uint32_t self_magic = WKAL_ELFLDR_MAGIC_PS5_SELF;
  uint16_t self_hdr_sz = 32;
  uint16_t self_meta_sz = 16;
  uint64_t self_sz = sizeof(self_buf);
  memcpy(self_buf, &self_magic, 4);
  memcpy(self_buf + 12, &self_hdr_sz, 2);
  memcpy(self_buf + 14, &self_meta_sz, 2);
  memcpy(self_buf + 16, &self_sz, 8);
  self_buf[sizeof(self_buf) - 1] = 0x5E;
  assert(wkal_elfldr_validate_self_buf(self_buf, sizeof(self_buf)) == 0);
  assert(wkal_elfldr_validate_self_buf(self_buf, sizeof(self_buf) - 1) == -1);
  /* header_size + meta_size exceeding head.file_size must fail even when
   * trailing bytes make len larger than head.file_size. */
  uint8_t padded_self[256];
  memset(padded_self, 0, sizeof(padded_self));
  memcpy(padded_self, self_buf, sizeof(self_buf));
  uint16_t bad_hdr_sz = 120;
  uint16_t bad_meta_sz = 32; /* 152 > file_size(128) although < len(256) */
  memcpy(padded_self + 12, &bad_hdr_sz, 2);
  memcpy(padded_self + 14, &bad_meta_sz, 2);
  assert(wkal_elfldr_validate_self_buf(padded_self, sizeof(padded_self)) == -1);
  assert(socketpair(AF_UNIX, SOCK_STREAM, 0, sv) == 0);
  send_all(sv[1], self_buf, sizeof(self_buf));
  wkal_elfldr_handle_connection(sv[0], &mock_ops);
  close(sv[0]);
  close(sv[1]);
  assert(g_ctx.self_spawns == 1);
  assert(g_ctx.last_size == sizeof(self_buf));
  assert(g_ctx.last_tail == 0x5E);
  assert(strcmp(g_ctx.last_argv[0], "payload.self") == 0);

  /* 5. Reject non-x86_64, big-endian, bad e_type, phdr-less, filesz>memsz,
   *    excessive virtual span, and OOB R_X86_64_RELATIVE ELFs cleanly. */
  uint8_t bad_elf[512];
  size_t bad_len = build_elf_shdr_at_end(bad_elf, sizeof(bad_elf), 0x11);
  assert(wkal_elfldr_validate_elf_buf(bad_elf, bad_len) == 0);
  ((Elf64_Ehdr *)bad_elf)->e_ident[EI_DATA] = ELFDATA2MSB;
  assert(wkal_elfldr_validate_elf_buf(bad_elf, bad_len) == -1);
  ((Elf64_Ehdr *)bad_elf)->e_ident[EI_DATA] = ELFDATA2LSB;
  ((Elf64_Ehdr *)bad_elf)->e_machine = EM_AARCH64;
  assert(wkal_elfldr_validate_elf_buf(bad_elf, bad_len) == -1);
  ((Elf64_Ehdr *)bad_elf)->e_machine = EM_X86_64;
  ((Elf64_Ehdr *)bad_elf)->e_type = ET_REL;
  assert(wkal_elfldr_validate_elf_buf(bad_elf, bad_len) == -1);
  ((Elf64_Ehdr *)bad_elf)->e_type = ET_DYN;
  ((Elf64_Ehdr *)bad_elf)->e_phnum = 0;
  assert(wkal_elfldr_validate_elf_buf(bad_elf, bad_len) == -1);

  bad_len = build_elf_shdr_at_end(bad_elf, sizeof(bad_elf), 0x12);
  ((Elf64_Ehdr *)bad_elf)->e_entry = 0x8000; /* past 16 KiB aligned virtual span */
  assert(wkal_elfldr_validate_elf_buf(bad_elf, bad_len) == -1);
  ((Elf64_Ehdr *)bad_elf)->e_entry = 0;
  Elf64_Phdr *bad_ph = (Elf64_Phdr *)(bad_elf + sizeof(Elf64_Ehdr));
  bad_ph->p_memsz = 16; /* < p_filesz (128) */
  assert(wkal_elfldr_validate_elf_buf(bad_elf, bad_len) == -1);
  bad_ph->p_memsz = (uint64_t)WKAL_ELFLDR_MAX_VIRTUAL_SIZE + 0x10000u;
  assert(wkal_elfldr_validate_elf_buf(bad_elf, bad_len) == -1);

  /* OOB R_X86_64_RELATIVE relocation must be rejected before elfldr_load(). */
  bad_len = build_elf_shdr_at_end(bad_elf, sizeof(bad_elf), 0x13);
  Elf64_Ehdr *reh = (Elf64_Ehdr *)bad_elf;
  Elf64_Shdr *rsh = (Elf64_Shdr *)(bad_elf + reh->e_shoff);
  rsh->sh_type = SHT_RELA;
  rsh->sh_size = sizeof(Elf64_Rela);
  Elf64_Rela bad_rela;
  memset(&bad_rela, 0, sizeof(bad_rela));
  bad_rela.r_offset = 0x50000; /* outside 16 KiB aligned virtual span */
  bad_rela.r_info = R_X86_64_RELATIVE;
  memcpy(bad_elf + rsh->sh_offset, &bad_rela, sizeof(bad_rela));
  assert(wkal_elfldr_validate_elf_buf(bad_elf, bad_len) == -1);

  /* ET_EXEC with non-zero base (p_vaddr >= 0x400000) would overflow
   * elfldr_load()'s base_mirror (sized virt_span) and must be rejected. */
  bad_len = build_elf_shdr_at_end(bad_elf, sizeof(bad_elf), 0x14);
  ((Elf64_Ehdr *)bad_elf)->e_type = ET_EXEC;
  bad_ph = (Elf64_Phdr *)(bad_elf + sizeof(Elf64_Ehdr));
  bad_ph->p_vaddr = 0x400000;
  assert(wkal_elfldr_validate_elf_buf(bad_elf, bad_len) == -1);

  /* ET_EXEC with p_vaddr = 0 but OOB R_X86_64_RELATIVE must also be rejected. */
  bad_len = build_elf_shdr_at_end(bad_elf, sizeof(bad_elf), 0x15);
  reh = (Elf64_Ehdr *)bad_elf;
  reh->e_type = ET_EXEC;
  rsh = (Elf64_Shdr *)(bad_elf + reh->e_shoff);
  rsh->sh_type = SHT_RELA;
  rsh->sh_size = sizeof(Elf64_Rela);
  memset(&bad_rela, 0, sizeof(bad_rela));
  bad_rela.r_offset = 0x4000; /* past virt_span - sizeof(intptr_t) */
  bad_rela.r_info = R_X86_64_RELATIVE;
  memcpy(bad_elf + rsh->sh_offset, &bad_rela, sizeof(bad_rela));
  assert(wkal_elfldr_validate_elf_buf(bad_elf, bad_len) == -1);

  /* Stripped ELF (e_shnum == 0) with bogus huge e_shoff must be rejected to
   * prevent unsigned wrap UB in upstream elfldr_sanity_check(). */
  bad_len = build_elf_stripped_phdr_only(bad_elf, sizeof(bad_elf), 0x16);
  assert(wkal_elfldr_validate_elf_buf(bad_elf, bad_len) == 0);
  ((Elf64_Ehdr *)bad_elf)->e_shoff = UINT64_MAX - 8u;
  assert(wkal_elfldr_validate_elf_buf(bad_elf, bad_len) == -1);

  /* should_stop() aborts stalled connections immediately without blocking. */
  reset_ctx();
  g_ctx.stop_now = 1;
  assert(socketpair(AF_UNIX, SOCK_STREAM, 0, sv) == 0);
  wkal_elfldr_handle_connection(sv[0], &mock_ops);
  close(sv[0]);
  close(sv[1]);
  assert(g_ctx.elf_spawns == 0 && g_ctx.self_spawns == 0);

  /* should_stop() triggered while poll() is waiting must wake up within the
   * 500 ms slice instead of stalling for the full 15 s header timeout. */
  reset_ctx();
  g_ctx.stop_after_polls = 2; /* 0 on entry -> 500ms poll slice -> 1 on next check */
  assert(socketpair(AF_UNIX, SOCK_STREAM, 0, sv) == 0);
  struct timeval t0, t1;
  assert(gettimeofday(&t0, NULL) == 0);
  wkal_elfldr_handle_connection(sv[0], &mock_ops);
  assert(gettimeofday(&t1, NULL) == 0);
  long elapsed_ms = (t1.tv_sec - t0.tv_sec) * 1000L + (t1.tv_usec - t0.tv_usec) / 1000L;
  assert(elapsed_ms < 3000L);
  close(sv[0]);
  close(sv[1]);
  assert(g_ctx.elf_spawns == 0 && g_ctx.self_spawns == 0);

  /* 6. Failed sanity_check must preserve client socket timeouts (not clear them). */
  reset_ctx();
  g_ctx.fail_sanity = 1;
  len = build_elf_shdr_at_end(elf, sizeof(elf), 0xE6);
  assert(socketpair(AF_UNIX, SOCK_STREAM, 0, sv) == 0);
  tv.tv_sec = WKAL_ELFLDR_IO_TIMEOUT_SEC;
  tv.tv_usec = 0;
  assert(setsockopt(sv[0], SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv)) == 0);
  assert(setsockopt(sv[0], SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv)) == 0);
  send_all(sv[1], elf, len);
  wkal_elfldr_handle_connection(sv[0], &mock_ops);
  struct timeval got_tv;
  socklen_t got_len = sizeof(got_tv);
  assert(getsockopt(sv[0], SOL_SOCKET, SO_SNDTIMEO, &got_tv, &got_len) == 0);
  assert(got_tv.tv_sec == WKAL_ELFLDR_IO_TIMEOUT_SEC);
  close(sv[0]);
  close(sv[1]);
  assert(g_ctx.elf_spawns == 0);

  /* 7. Stray CR or control char inside file:/ URI line must be rejected. */
  reset_ctx();
  assert(socketpair(AF_UNIX, SOCK_STREAM, 0, sv) == 0);
  send_all(sv[1], "file:/data/a\rb.elf\n", 19);
  wkal_elfldr_handle_connection(sv[0], &mock_ops);
  close(sv[0]);
  close(sv[1]);
  assert(g_ctx.elf_spawns == 0 && g_ctx.self_spawns == 0);
}

static void test_socket_file_uri_and_rejections(const char *tmp_dir) {
  uint8_t elf[512];
  size_t len = build_elf_shdr_at_end(elf, sizeof(elf), 0xF4);

  char elf_path[512];
  snprintf(elf_path, sizeof(elf_path), "%s/helper.elf", tmp_dir);
  FILE *f = fopen(elf_path, "wb");
  assert(f != NULL);
  assert(fwrite(elf, 1, len, f) == len);
  fclose(f);

  char uri[768];
  snprintf(uri, sizeof(uri), "file:%s?args=one%%20two%%5C%%20three&pipe=0\n", elf_path);

  reset_ctx();
  int sv[2];
  assert(socketpair(AF_UNIX, SOCK_STREAM, 0, sv) == 0);
  send_all(sv[1], uri, strlen(uri));
  wkal_elfldr_handle_connection(sv[0], &mock_ops);
  close(sv[0]);
  close(sv[1]);
  assert(g_ctx.elf_spawns == 1);
  assert(g_ctx.last_stdio_fd == -1);
  assert(g_ctx.last_size == len);
  assert(g_ctx.last_tail == 0xF4);
  assert(g_ctx.last_argc == 3);
  assert(strcmp(g_ctx.last_argv[0], "helper.elf") == 0);
  assert(strcmp(g_ctx.last_argv[1], "one") == 0);
  assert(strcmp(g_ctx.last_argv[2], "two three") == 0);

  /* Non-ELF file via file:/ must be rejected */
  char bad_path[512];
  snprintf(bad_path, sizeof(bad_path), "%s/not_an_elf.bin", tmp_dir);
  f = fopen(bad_path, "wb");
  assert(f != NULL);
  assert(fwrite("NOT-AN-ELF-FILE!", 1, 16, f) == 16);
  fclose(f);

  snprintf(uri, sizeof(uri), "file:%s\n", bad_path);
  reset_ctx();
  assert(socketpair(AF_UNIX, SOCK_STREAM, 0, sv) == 0);
  send_all(sv[1], uri, strlen(uri));
  wkal_elfldr_handle_connection(sv[0], &mock_ops);
  close(sv[0]);
  char resp[256] = {0};
  ssize_t r = read(sv[1], resp, sizeof(resp) - 1);
  close(sv[1]);
  assert(r > 0 && strstr(resp, "Error spawning payload") != NULL);
  assert(g_ctx.elf_spawns == 0 && g_ctx.self_spawns == 0);

  /* HTTP GET, POST, and http(s):// URIs must all be rejected */
  const char *http_payloads[] = {
      "GET /?uri=http://evil.invalid/p.elf HTTP/1.1\r\nHost: 127.0.0.1:9021\r\n\r\n",
      "POST / HTTP/1.1\r\nHost: 127.0.0.1:9021\r\n\r\n",
      "http://evil.invalid/payload.elf\n",
      "https://evil.invalid/payload.elf\n",
  };
  for (size_t i = 0; i < sizeof(http_payloads) / sizeof(http_payloads[0]); i++) {
    reset_ctx();
    assert(socketpair(AF_UNIX, SOCK_STREAM, 0, sv) == 0);
    send_all(sv[1], http_payloads[i], strlen(http_payloads[i]));
    wkal_elfldr_handle_connection(sv[0], &mock_ops);
    close(sv[0]);
    memset(resp, 0, sizeof(resp));
    r = read(sv[1], resp, sizeof(resp) - 1);
    close(sv[1]);
    assert(r > 0 && strstr(resp, "HTTP and remote URIs are disabled") != NULL);
    assert(g_ctx.elf_spawns == 0 && g_ctx.self_spawns == 0);
  }

  /* Oversized ELF header (e_shoff > 64 MiB) must be rejected safely */
  reset_ctx();
  Elf64_Ehdr bad_eh;
  memset(&bad_eh, 0, sizeof(bad_eh));
  bad_eh.e_ident[0] = 0x7f;
  bad_eh.e_ident[1] = 'E';
  bad_eh.e_ident[2] = 'L';
  bad_eh.e_ident[3] = 'F';
  bad_eh.e_ident[EI_CLASS] = ELFCLASS64;
  bad_eh.e_shoff = (uint64_t)WKAL_ELFLDR_MAX_PAYLOAD_SIZE + 4096u;
  bad_eh.e_shentsize = sizeof(Elf64_Shdr);
  bad_eh.e_shnum = 1;
  assert(socketpair(AF_UNIX, SOCK_STREAM, 0, sv) == 0);
  send_all(sv[1], &bad_eh, sizeof(bad_eh));
  wkal_elfldr_handle_connection(sv[0], &mock_ops);
  close(sv[0]);
  memset(resp, 0, sizeof(resp));
  r = read(sv[1], resp, sizeof(resp) - 1);
  close(sv[1]);
  assert(r > 0 && strstr(resp, "Error reading ELF payload") != NULL);
  assert(g_ctx.elf_spawns == 0);

  /* Failed sanity check must block spawn */
  reset_ctx();
  g_ctx.fail_sanity = 1;
  assert(socketpair(AF_UNIX, SOCK_STREAM, 0, sv) == 0);
  send_all(sv[1], elf, len);
  wkal_elfldr_handle_connection(sv[0], &mock_ops);
  close(sv[0]);
  memset(resp, 0, sizeof(resp));
  r = read(sv[1], resp, sizeof(resp) - 1);
  close(sv[1]);
  assert(r > 0 && strstr(resp, "Error spawning payload") != NULL);
  assert(g_ctx.elf_spawns == 0);

  /* Malformed on-disk ELF via file:/ (section header past EOF) must be blocked
   * by wkal_elfldr_validate_elf_buf() even when sanity_check would pass. */
  char trunc_elf_path[512];
  snprintf(trunc_elf_path, sizeof(trunc_elf_path), "%s/truncated.elf", tmp_dir);
  uint8_t trunc_elf[512];
  size_t full_len = build_elf_shdr_at_end(trunc_elf, sizeof(trunc_elf), 0xAA);
  assert(full_len > sizeof(Elf64_Ehdr) + 16);
  f = fopen(trunc_elf_path, "wb");
  assert(f != NULL);
  assert(fwrite(trunc_elf, 1, sizeof(Elf64_Ehdr) + 16, f) == sizeof(Elf64_Ehdr) + 16);
  fclose(f);

  snprintf(uri, sizeof(uri), "file:%s\n", trunc_elf_path);
  reset_ctx();
  assert(socketpair(AF_UNIX, SOCK_STREAM, 0, sv) == 0);
  send_all(sv[1], uri, strlen(uri));
  wkal_elfldr_handle_connection(sv[0], &mock_ops);
  close(sv[0]);
  memset(resp, 0, sizeof(resp));
  r = read(sv[1], resp, sizeof(resp) - 1);
  close(sv[1]);
  assert(r > 0 && strstr(resp, "Error spawning payload") != NULL);
  assert(g_ctx.elf_spawns == 0);

  /* Truncated SELF via file:/ must be rejected before spawn_self(). */
  char trunc_self_path[512];
  snprintf(trunc_self_path, sizeof(trunc_self_path), "%s/truncated.self", tmp_dir);
  uint8_t trunc_self[64];
  memset(trunc_self, 0, sizeof(trunc_self));
  uint32_t smagic = WKAL_ELFLDR_MAGIC_PS5_SELF;
  uint64_t claimed_sz = 4096;
  memcpy(trunc_self, &smagic, 4);
  memcpy(trunc_self + 16, &claimed_sz, 8);
  f = fopen(trunc_self_path, "wb");
  assert(f != NULL);
  assert(fwrite(trunc_self, 1, sizeof(trunc_self), f) == sizeof(trunc_self));
  fclose(f);

  snprintf(uri, sizeof(uri), "file:%s\n", trunc_self_path);
  reset_ctx();
  assert(socketpair(AF_UNIX, SOCK_STREAM, 0, sv) == 0);
  send_all(sv[1], uri, strlen(uri));
  wkal_elfldr_handle_connection(sv[0], &mock_ops);
  close(sv[0]);
  memset(resp, 0, sizeof(resp));
  r = read(sv[1], resp, sizeof(resp) - 1);
  close(sv[1]);
  assert(r > 0 && strstr(resp, "Error spawning payload") != NULL);
  assert(g_ctx.self_spawns == 0);

  /* FIFO passed via file:/ must be rejected immediately without blocking. */
  char fifo_path[512];
  snprintf(fifo_path, sizeof(fifo_path), "%s/hang.fifo", tmp_dir);
  assert(mkfifo(fifo_path, 0600) == 0);
  snprintf(uri, sizeof(uri), "file:%s\n", fifo_path);
  reset_ctx();
  assert(socketpair(AF_UNIX, SOCK_STREAM, 0, sv) == 0);
  send_all(sv[1], uri, strlen(uri));
  wkal_elfldr_handle_connection(sv[0], &mock_ops);
  close(sv[0]);
  memset(resp, 0, sizeof(resp));
  r = read(sv[1], resp, sizeof(resp) - 1);
  close(sv[1]);
  assert(r > 0 && strstr(resp, "Error reading file URI payload") != NULL);
  assert(g_ctx.elf_spawns == 0 && g_ctx.self_spawns == 0);
  unlink(fifo_path);
}

static void test_real_elf_if_provided(const char *elf_file) {
  if (!elf_file || elf_file[0] == '\0') {
    return;
  }
  uint8_t *disk_buf = NULL;
  size_t disk_size = 0;
  assert(wkal_elfldr_read_file(elf_file, WKAL_ELFLDR_MAX_PAYLOAD_SIZE, &disk_buf, &disk_size) == 0);
  assert(disk_size >= sizeof(Elf64_Ehdr));

  int sv[2];
  assert(socketpair(AF_UNIX, SOCK_STREAM, 0, sv) == 0);
  /* Fork a writer so large real ELFs don't deadlock the socket buffer. */
  pid_t child = fork();
  assert(child >= 0);
  if (child == 0) {
    close(sv[0]);
    send_all(sv[1], disk_buf, disk_size);
    /* Keep socket open briefly to verify read_elf_fd doesn't wait for EOF. */
    uint8_t ack = 0;
    ssize_t r = read(sv[1], &ack, 1);
    (void)r;
    close(sv[1]);
    _exit(0);
  }
  close(sv[1]);

  uint8_t *net_buf = NULL;
  size_t net_size = 0;
  assert(wkal_elfldr_read_elf_fd(sv[0], WKAL_ELFLDR_MAX_PAYLOAD_SIZE, &net_buf, &net_size) == 0);
  assert(net_size == disk_size);
  assert(memcmp(net_buf, disk_buf, disk_size) == 0);
  assert(wkal_elfldr_validate_elf_buf(net_buf, net_size) == 0);

  uint8_t done = 1;
  ssize_t w = write(sv[0], &done, 1);
  assert(w == 1);
  close(sv[0]);
  (void)waitpid(child, NULL, 0);
  free(net_buf);
  free(disk_buf);
}

int main(int argc, char **argv) {
  assert(argc >= 2);
  test_loopback_addr_and_magic();
  test_file_uri_and_args();
  test_socket_elf_and_self();
  test_socket_file_uri_and_rejections(argv[1]);
  if (argc >= 3) {
    test_real_elf_if_provided(argv[2]);
  }
  puts("elfldr_loopback host unit tests passed.");
  return 0;
}
