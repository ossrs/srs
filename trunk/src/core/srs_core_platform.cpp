//
// Copyright (c) 2013-2025 The SRS Authors
//
// SPDX-License-Identifier: MIT
//

#include <srs_core_platform.hpp>

#include <errno.h>
#include <fcntl.h>
#include <unistd.h>

int srs_random_bytes(void *buf, size_t size)
{
    static int fd = -1;
    if (fd < 0 && (fd = ::open("/dev/urandom", O_RDONLY | O_CLOEXEC)) < 0) {
        return -1;
    }

    size_t nn = 0;
    while (nn < size) {
        ssize_t r0 = ::read(fd, (char *)buf + nn, size - nn);
        if (r0 < 0 && errno == EINTR) {
            continue;
        }
        if (r0 <= 0) {
            return -1;
        }
        nn += r0;
    }

    return 0;
}
