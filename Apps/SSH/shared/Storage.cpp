// SPDX-License-Identifier: GPL-3.0-or-later
#include "Storage.h"

#include <fcntl.h>
#include <stdio.h>
#include <sys/stat.h>
#include <unistd.h>

#include <app/paths.h>
#include <crypt/crypt.h>

namespace ssh_app {

bool dataPath(const char* name, char out[PATH_SIZE]) {
    char directory[PATH_SIZE];
    if (app_paths_get_user_data_directory("julieff.ssh", directory, sizeof(directory)) != ERROR_NONE) return false;
    for (char* p = directory + 1; *p != '\0'; p++) {
        if (*p != '/') continue;
        *p = '\0';
        mkdir(directory, 0755);
        *p = '/';
    }
    mkdir(directory, 0755);
    const int length = snprintf(out, PATH_SIZE, "%s/%s", directory, name);
    return length > 0 && static_cast<size_t>(length) < PATH_SIZE;
}

bool readFile(const char* path, size_t maxSize, Buffer& out) {
    FILE* file = fopen(path, "rb");
    if (file == nullptr) return false;
    char chunk[256];
    size_t count;
    while ((count = fread(chunk, 1, sizeof(chunk), file)) > 0 && out.size() + count <= maxSize) {
        out.append(chunk, count);
    }
    const bool complete = count == 0 && !ferror(file) && out.ok();
    fclose(file);
    Buffer::wipe(chunk, sizeof(chunk));
    return complete;
}

bool writeFile(const char* path, const Buffer& data) {
    FILE* file = fopen(path, "wb");
    if (file == nullptr) return false;
    bool written = fwrite(data.data(), 1, data.size(), file) == data.size();
    written = fclose(file) == 0 && written;
    return written;
}

bool writePrivateFile(const char* path, const Buffer& data) {
    char temporary[PATH_SIZE], previous[PATH_SIZE];
    if (static_cast<size_t>(snprintf(temporary, sizeof(temporary), "%s.tmp", path)) >= sizeof(temporary)) return false;
    if (static_cast<size_t>(snprintf(previous, sizeof(previous), "%s.old", path)) >= sizeof(previous)) return false;

    unlink(temporary);
    const int fd = open(temporary, O_WRONLY | O_CREAT | O_EXCL, 0600);
    if (fd < 0) return false;
    size_t done = 0;
    while (done < data.size()) {
        const auto count = write(fd, data.data() + done, data.size() - done);
        if (count <= 0) break;
        done += static_cast<size_t>(count);
    }
    const bool closed = close(fd) == 0;
    if (done != data.size() || !closed) {
        remove(temporary);
        return false;
    }
    if (rename(temporary, path) == 0) return true;

    // FAT doesn't rename onto an existing file
    remove(previous);
    if (rename(path, previous) != 0) {
        remove(temporary);
        return false;
    }
    if (rename(temporary, path) != 0) {
        rename(previous, path);
        remove(temporary);
        return false;
    }
    remove(previous);
    return true;
}

void randomBytes(uint8_t* out, size_t size) {
    while (size > 0) {
        uint8_t block[16];
        crypt_generate_iv(block);
        const size_t count = size < sizeof(block) ? size : sizeof(block);
        memcpy(out, block, count);
        Buffer::wipe(block, sizeof(block));
        out += count;
        size -= count;
    }
}

}
