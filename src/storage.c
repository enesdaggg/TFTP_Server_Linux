#include "storage.h"

#include <errno.h>
#include <fcntl.h>
#include <linux/openat2.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>
#include <sys/random.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <unistd.h>

/* open() that fails if path leaves the current directory. */
static int open_beneath(const char *path, int flags)
{
    struct open_how how = {
        .flags = (unsigned)(flags | O_CLOEXEC),
        .resolve = RESOLVE_BENEATH | RESOLVE_NO_MAGICLINKS,
    };
    int fd = (int)syscall(SYS_openat2, AT_FDCWD, path, &how, sizeof(how));
    if (fd < 0 && errno == EXDEV)
        errno = EACCES;
    return fd;
}

int storage_check_support(void)
{
    int fd = open_beneath(".", O_PATH | O_DIRECTORY);
    return fd < 0 ? -1 : close(fd);
}

static bool has_parent_reference(const char *path)
{
    for (;;) {
        size_t length = strcspn(path, "/");
        if (length == 2 && path[0] == '.' && path[1] == '.')
            return true;
        if (path[length] == '\0')
            return false;
        path += length + 1;
    }
}

const char *storage_resolve(const char *root, const char *filename)
{
    if (filename[0] == '/') {
        size_t root_length = strcmp(root, "/") == 0 ? 0 : strlen(root);

        /* Check for '/' so that /srv/tftp does not match /srv/tftp-secret. */
        if (strncmp(filename, root, root_length) != 0 || filename[root_length] != '/')
            return NULL;
        filename += root_length;
        while (*filename == '/')
            filename++;
    }

    if (*filename == '\0' || has_parent_reference(filename))
        return NULL;
    return filename;
}

FILE *storage_open(const char *path)
{
    /* O_NONBLOCK: do not hang if the name is a FIFO. */
    int fd = open_beneath(path, O_RDONLY | O_NONBLOCK);
    if (fd < 0)
        return NULL;

    struct stat info;
    FILE *file = NULL;
    if (fstat(fd, &info) == 0) {
        if (S_ISREG(info.st_mode))
            file = fdopen(fd, "rb");
        else
            errno = EACCES;
    }

    if (file == NULL) {
        int saved_errno = errno;
        close(fd);
        errno = saved_errno;
    }
    return file;
}

/*
 * Checks that an upload may write to its target. Returns 1 if the file exists,
 * 0 if it does not, or -1 if it cannot be replaced.
 */
static int check_target(const struct upload *upload, struct stat *info)
{
    /* Opening for writing checks the permission that rename() would ignore. */
    int fd = openat(upload->dir, upload->name, O_WRONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0) {
        if (errno == ENOENT)
            return 0;
        /* A symbolic link, directory or FIFO */
        if (errno == ELOOP || errno == EISDIR || errno == ENXIO)
            errno = EACCES;
        return -1;
    }

    int result = fstat(fd, info);
    close(fd);
    if (result == 0 && !S_ISREG(info->st_mode)) {
        errno = EACCES;
        return -1;
    }
    return result < 0 ? -1 : 1;
}

/* Opens the target's directory and stores its file name. */
static int open_target_dir(struct upload *upload, const char *path)
{
    const char *slash = strrchr(path, '/');
    const char *name = slash == NULL ? path : slash + 1;
    size_t dir_length = (size_t)(name - path);
    char dir[PATH_MAX] = ".";

    if (*name == '\0') {
        errno = EACCES;
        return -1;
    }
    if (strlen(name) >= sizeof(upload->name) || dir_length >= sizeof(dir)) {
        errno = ENAMETOOLONG;
        return -1;
    }
    strcpy(upload->name, name);
    if (dir_length > 0) {
        memcpy(dir, path, dir_length);
        dir[dir_length] = '\0';
    }

    upload->dir = open_beneath(dir, O_PATH | O_DIRECTORY);
    return upload->dir < 0 ? -1 : 0;
}

/* Creates a private temporary file next to the target, so that rename() is atomic. */
static int create_temp(struct upload *upload)
{
    uint64_t random;
    if (getrandom(&random, sizeof(random), 0) != sizeof(random))
        return -1;
    snprintf(upload->temp_name, sizeof(upload->temp_name), ".tftp-%016llx",
             (unsigned long long)random);

    int fd = openat(upload->dir, upload->temp_name, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
    if (fd < 0)
        return -1;

    upload->file = fdopen(fd, "wb");
    if (upload->file == NULL) {
        int saved_errno = errno;
        close(fd);
        unlinkat(upload->dir, upload->temp_name, 0);
        errno = saved_errno;
        return -1;
    }
    return 0;
}

int storage_upload_begin(struct upload *upload, const char *path)
{
    struct stat info;

    if (open_target_dir(upload, path) < 0)
        return -1;
    if (check_target(upload, &info) < 0 || create_temp(upload) < 0) {
        int saved_errno = errno;
        close(upload->dir);
        errno = saved_errno;
        return -1;
    }
    return 0;
}

/*
 * An existing file keeps its mode and, if allowed, its owner and group. If one of
 * them cannot be kept, the mode is adjusted so that nobody new gains access.
 */
static int copy_attributes(int fd, bool exists, const struct stat *info)
{
    if (!exists) {
        mode_t mask = umask(0);
        umask(mask);
        return fchmod(fd, 0666 & ~mask);
    }

    mode_t mode = info->st_mode & 0777;
    if (fchown(fd, (uid_t)-1, info->st_gid) < 0) {
        if (errno != EPERM)
            return -1;
        mode = (mode & ~(mode_t)070) | ((mode & 007) << 3); /* New group: same as others */
    }
    if (fchown(fd, info->st_uid, (gid_t)-1) < 0) {
        if (errno != EPERM)
            return -1;
        mode |= 0600; /* The server owns the file now and must be able to replace it again */
    }
    return fchmod(fd, mode);
}

static int replace_target(const struct upload *upload, bool exists)
{
    /* RENAME_NOREPLACE: never overwrite a file that appeared after the check. */
    if (renameat2(upload->dir, upload->temp_name, upload->dir, upload->name,
                  exists ? 0 : RENAME_NOREPLACE) == 0)
        return 0;
    /* Some file systems do not support the flag. */
    if (exists || errno != EINVAL)
        return -1;
    if (linkat(upload->dir, upload->temp_name, upload->dir, upload->name, 0) < 0)
        return -1;
    unlinkat(upload->dir, upload->temp_name, 0);
    return 0;
}

int storage_upload_commit(struct upload *upload)
{
    /* Permissions may have changed during the transfer, so check the target again. */
    struct stat info;
    int exists = check_target(upload, &info);
    int fd = fileno(upload->file);
    int result = exists < 0 ? -1 : copy_attributes(fd, exists == 1, &info);

    /* Write errors, such as a full disk, can show up as late as here. */
    if (result == 0 && (fflush(upload->file) != 0 || fsync(fd) < 0))
        result = -1;
    int saved_errno = errno;
    if (fclose(upload->file) != 0 && result == 0) {
        result = -1;
        saved_errno = errno;
    }
    upload->file = NULL;

    if (result == 0) {
        result = replace_target(upload, exists == 1);
        saved_errno = errno;
    }
    if (result < 0)
        unlinkat(upload->dir, upload->temp_name, 0);
    close(upload->dir);
    errno = saved_errno;
    return result;
}

void storage_upload_abort(struct upload *upload)
{
    fclose(upload->file);
    upload->file = NULL;
    unlinkat(upload->dir, upload->temp_name, 0);
    close(upload->dir);
}
