/*
 * Copyright (C) Vincent Jardin <vjardin@free.fr> Free SAS 2027
 *
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * Tests of whole commands with a simulated bootloader in another process
 */

#define _DEFAULT_SOURCE

#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>
#include <setjmp.h>
#include <cmocka.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <unistd.h>

#include "../src/radfu.h"
#include "../src/rapacker.h"

#define DATA_FLASH 0x08000000
#define NO_FAULT -1

static int
read_all(int fd, uint8_t *buf, size_t len) {
  while (len > 0) {
    ssize_t n = read(fd, buf, len);
    if (n <= 0)
      return -1;
    buf += n;
    len -= (size_t)n;
  }
  return 0;
}

static int
bootloader(int fd, int bad_byte, int refusals) {
  uint8_t flash[64] = { 0 };
  uint8_t pkt[MAX_PKT_LEN];
  uint8_t resp[MAX_PKT_LEN];
  int baud_changes = 0;

  while (read_all(fd, pkt, 3) == 0) {
    size_t len = ((size_t)pkt[1] << 8 | pkt[2]) - 1; /* The length includes the command */
    if (read_all(fd, pkt + 3, len + 3) < 0)
      break;

    uint8_t cmd = pkt[3];
    const uint8_t *data = &pkt[4];
    uint8_t status = 0;
    const uint8_t *out = &status;
    size_t out_len = 1;

    if (cmd == WRI_CMD && pkt[0] == SOD_ACK) {
      memcpy(flash, data, len);
      if (bad_byte >= 0)
        flash[bad_byte] ^= 1;
    } else if (cmd == REA_CMD) {
      out = flash;
      out_len = (size_t)(data[7] - data[3]) + 1;
    } else if (cmd == BAU_CMD && refusals-- > 0) {
      cmd |= STATUS_ERR;
      status = ERR_CHKS;
    } else if (cmd == BAU_CMD) {
      baud_changes++;
    }

    ssize_t n = ra_pack_pkt(resp, sizeof(resp), cmd, out, out_len, true);
    if (write(fd, resp, (size_t)n) != n)
      break;
  }
  return baud_changes;
}

static pid_t
start_bootloader(ra_device_t *dev, int bad_byte, int refusals) {
  int fds[2];
  assert_int_equal(socketpair(AF_UNIX, SOCK_STREAM, 0, fds), 0);

  pid_t pid = fork();
  assert_true(pid >= 0);
  if (pid == 0) {
    close(fds[0]);
    _exit(bootloader(fds[1], bad_byte, refusals));
  }
  close(fds[1]);

  ra_dev_init(dev);
  dev->fd = fds[0];
  dev->noa = 1;
  dev->chip_layout[0] = (ra_area_t){
    .koa = 0x10, .sad = DATA_FLASH, .ead = DATA_FLASH + 63, .eau = 64, .wau = 4, .rau = 4, .cau = 4
  };
  return pid;
}

static int
stop_bootloader(ra_device_t *dev, pid_t pid) {
  int status;
  ra_close(dev);
  assert_int_equal(waitpid(pid, &status, 0), pid);
  assert_true(WIFEXITED(status));
  return WEXITSTATUS(status);
}

/* Write 10 bytes, which is not a multiple of the write and read units */
static int
write_and_verify(int bad_byte) {
  char file[] = "/tmp/radfu_test_XXXXXX";
  int fd = mkstemp(file);
  assert_true(fd >= 0);
  assert_int_equal(write(fd, "0123456789", 10), 10);
  close(fd);

  ra_device_t dev;
  pid_t pid = start_bootloader(&dev, bad_byte, 0);
  int ret = ra_write(&dev, file, DATA_FLASH, 0, true, FORMAT_BIN);
  stop_bootloader(&dev, pid);
  unlink(file);
  return ret;
}

static void
test_write_verify_match(void **state) {
  (void)state;
  assert_int_equal(write_and_verify(NO_FAULT), 0);
}

static void
test_write_verify_mismatch(void **state) {
  (void)state;
  assert_int_equal(write_and_verify(0), -1);
  assert_int_equal(write_and_verify(9), -1);
}

static void
test_close_resets_baudrate(void **state) {
  (void)state;

  for (int refusals = 0; refusals < 3; refusals++) {
    ra_device_t dev;
    pid_t pid = start_bootloader(&dev, NO_FAULT, refusals);
    dev.uart_mode = true;
    dev.baudrate = 230400;
    assert_int_equal(stop_bootloader(&dev, pid), 1);
  }
}

int
main(void) {
  const struct CMUnitTest tests[] = {
    cmocka_unit_test(test_write_verify_match),
    cmocka_unit_test(test_write_verify_mismatch),
    cmocka_unit_test(test_close_resets_baudrate),
  };
  return cmocka_run_group_tests(tests, NULL, NULL);
}
