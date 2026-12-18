#ifndef NEWOS_TOOL_DOWNLOAD_H
#define NEWOS_TOOL_DOWNLOAD_H

#include <stddef.h>

typedef struct {
    int status;
    char etag[512];
    char modified[128];
    char retry_after[64];
} ToolDownload;

/* A 304 leaves path untouched. Use a staging path: failures may leave partial data. */
int tool_download_https(const char *url, const char *path, size_t limit, unsigned int deadline_seconds,
                        const ToolDownload *previous, ToolDownload *response);

#endif
