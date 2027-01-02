#ifndef NEWOS_DIRECTORY_POSIX_H
#define NEWOS_DIRECTORY_POSIX_H

#include "platform.h"
#include "runtime.h"
#include <dirent.h>
#include <errno.h>

PlatformDirectory *platform_directory_open(const char *path) {
    PlatformDirEntry info;
    if (platform_get_path_info_quick(path, &info) || !info.is_dir) return 0;
    return (PlatformDirectory *)opendir(path);
}

int platform_directory_next(PlatformDirectory *directory, PlatformLightDirEntry *entry) {
    errno = 0;
    struct dirent *de = readdir((DIR *)directory);
    if (!de) return errno ? -1 : 0;
    rt_copy_string(entry->name, sizeof(entry->name), de->d_name);
    entry->is_hidden = de->d_name[0] == '.';
    entry->has_type = entry->is_dir = 0;
    entry->type_mode = 0;
#ifdef DT_DIR
    if (de->d_type != DT_UNKNOWN) {
        entry->has_type = 1;
        entry->is_dir = de->d_type == DT_DIR;
#ifdef DTTOIF
        entry->type_mode = DTTOIF(de->d_type);
#endif
    }
#endif
    return 1;
}

void platform_directory_close(PlatformDirectory *directory) {
    closedir((DIR *)directory);
}

#endif
