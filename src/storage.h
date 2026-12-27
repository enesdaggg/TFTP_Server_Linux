/*
 * Access to files in the shared directory. The server changes into that
 * directory at startup, so paths here are relative to it. The kernel refuses
 * any path that leaves the directory, including through symbolic links.
 */
#ifndef TFTP_STORAGE_H
#define TFTP_STORAGE_H

#include <limits.h>
#include <stdio.h>

struct upload {
    FILE *file;
    int dir; /* Directory of the target file */
    char name[NAME_MAX + 1];
    char temp_name[32];
};

/* Returns -1 and sets errno if the kernel lacks openat2() (added in Linux 5.6). */
int storage_check_support(void);

/*
 * Converts a file name from a client to a relative path. Returns NULL if it
 * is not inside root.
 */
const char *storage_resolve(const char *root, const char *filename);

/* Opens a regular file for reading. Returns NULL and sets errno on error. */
FILE *storage_open(const char *path);

/*
 * Uploads are written to a temporary file and renamed when complete, so a failed
 * transfer never damages an existing file. begin and commit return -1 and set
 * errno on error. A failed commit also deletes the temporary file.
 */
int storage_upload_begin(struct upload *upload, const char *path);
int storage_upload_commit(struct upload *upload);
void storage_upload_abort(struct upload *upload);

#endif
