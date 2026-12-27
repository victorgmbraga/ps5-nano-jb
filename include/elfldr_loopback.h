// SPDX-License-Identifier: GPL-3.0-or-later
/*
 * Hardened loopback-only ELF loader (127.0.0.1:9021).
 *
 * Accepts raw ELF, PS4/PS5 SELF, and local file:/ URIs over TCP loopback so
 * on-console homebrew apps (such as ProsperoStore) can launch helper payloads
 * without opening port 9021 on the LAN or exposing HTTP GET / remote URL
 * execution to the browser.
 */

#pragma once

#include <netinet/in.h>
#include <stddef.h>
#include <stdint.h>
#include <sys/types.h>

#define WKAL_ELFLDR_PORT             9021u
#define WKAL_ELFLDR_MAX_PAYLOAD_SIZE (64u * 1024u * 1024u)
#define WKAL_ELFLDR_MAX_VIRTUAL_SIZE (256u * 1024u * 1024u)
#define WKAL_ELFLDR_MAX_URI_LEN      4096u
#define WKAL_ELFLDR_MAX_ARGS         255u
#define WKAL_ELFLDR_IO_TIMEOUT_SEC      15
#define WKAL_ELFLDR_PAYLOAD_TIMEOUT_SEC 60

/* Little-endian 4-byte stream magic numbers. */
#define WKAL_ELFLDR_MAGIC_ELF        0x464C457Fu /* "\x7fELF" */
#define WKAL_ELFLDR_MAGIC_URI_FILE   0x656C6966u /* "file"  */
#define WKAL_ELFLDR_MAGIC_URI_HTTP   0x70747468u /* "http"  */
#define WKAL_ELFLDR_MAGIC_PS4_SELF   0x1D3D154Fu
#define WKAL_ELFLDR_MAGIC_PS5_SELF   0xEEF51454u
#define WKAL_ELFLDR_MAGIC_HTTP_GET   0x20544547u /* "GET "  */
#define WKAL_ELFLDR_MAGIC_HTTP_POST  0x54534F50u /* "POST"  */
#define WKAL_ELFLDR_MAGIC_HTTP_HEAD  0x44414548u /* "HEAD"  */
#define WKAL_ELFLDR_MAGIC_HTTP_PUT   0x20545550u /* "PUT "  */
#define WKAL_ELFLDR_MAGIC_HTTP_DELE  0x454C4544u /* "DELE"  */
#define WKAL_ELFLDR_MAGIC_HTTP_OPTI  0x4954504Fu /* "OPTI"  */
#define WKAL_ELFLDR_MAGIC_HTTP_PATC  0x43544150u /* "PATC"  */
#define WKAL_ELFLDR_MAGIC_HTTP_CAPS  0x50545448u /* "HTTP"  */

typedef enum {
  WKAL_ELFLDR_KIND_UNKNOWN = 0,
  WKAL_ELFLDR_KIND_ELF,
  WKAL_ELFLDR_KIND_PS4_SELF,
  WKAL_ELFLDR_KIND_PS5_SELF,
  WKAL_ELFLDR_KIND_URI_FILE,
  WKAL_ELFLDR_KIND_REJECTED_HTTP,
} wkal_elfldr_kind_t;

typedef struct {
  int (*sanity_check)(const uint8_t *elf, size_t elf_size);
  pid_t (*spawn_elf)(int stdio_fd, char *const argv[], const uint8_t *elf,
                     size_t elf_size);
  pid_t (*spawn_self)(int stdio_fd, char *const argv[], uint8_t *self,
                      size_t self_size);
  void (*log_msg)(const char *msg);
  int (*should_stop)(void);
} wkal_elfldr_ops_t;

wkal_elfldr_kind_t wkal_elfldr_classify_magic(uint32_t magic);

void wkal_elfldr_init_loopback_addr(struct sockaddr_in *addr, uint16_t port);

int wkal_elfldr_parse_file_uri(const char *uri,
                               char **out_path,
                               char **out_filename,
                               char **out_args,
                               int *out_pipe);

int wkal_elfldr_split_args(const char *args, char **argv_out, size_t max_args);

int wkal_elfldr_read_file(const char *path,
                          size_t max_size,
                          uint8_t **out_buf,
                          size_t *out_size);

int wkal_elfldr_validate_elf_buf(const uint8_t *buf, size_t len);

int wkal_elfldr_validate_self_buf(const uint8_t *buf, size_t len);

int wkal_elfldr_read_elf_fd(int fd,
                            size_t max_size,
                            uint8_t **out_buf,
                            size_t *out_size);

int wkal_elfldr_read_self_fd(int fd,
                             size_t max_size,
                             uint8_t **out_buf,
                             size_t *out_size);

void wkal_elfldr_handle_connection(int fd, const wkal_elfldr_ops_t *ops);
