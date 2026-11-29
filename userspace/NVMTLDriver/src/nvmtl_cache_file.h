/* nvmtl_cache_file.h - shader-cache files that prove they are whole.
   A cache entry is read back by a later process and trusted: a shader that is short, torn or from a half-finished write
   is a wrong shader, not a missing one. Every entry is written as <payload><footer>, where the footer holds a magic,
   the payload length and a 64-bit hash of the payload. A reader accepts the file only when all three agree and otherwise
   deletes it, so the next lookup translates again. The write goes to a temporary file in the same folder, is flushed to
   the disk, and only then renamed over the final name, so no process ever sees a partial file under the final name and a
   crash cannot leave a renamed file whose data never reached the disk.
   An entry without a footer (written by an older driver) is not trusted: it reads as missing and is removed.
   Pure C over file descriptors, so tools/test_cache_file.c proves it without the plugin. */
#ifndef NVMTL_CACHE_FILE_H
#define NVMTL_CACHE_FILE_H
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <fcntl.h>
#include <unistd.h>
#include <pthread.h>
#include <sys/stat.h>

#define NVMTL_CF_FOOTER 16u
#define NVMTL_CF_MAGIC 0x31464356u   /* "VCF1" little-endian */

static inline uint64_t nvmtl_cf_hash(const uint8_t *p, size_t n)
{
    uint64_t h = 1469598103934665603ull;   /* FNV-1a, 64-bit */
    for (size_t i = 0; i < n; i++) { h ^= p[i]; h *= 1099511628211ull; }
    return h;
}

/* Why a file was refused, for the log. */
typedef enum { NVMTL_CF_OK = 0, NVMTL_CF_MISSING, NVMTL_CF_SHORT, NVMTL_CF_NO_FOOTER, NVMTL_CF_LENGTH, NVMTL_CF_HASH } nvmtl_cf_status;
static inline const char *nvmtl_cf_why(nvmtl_cf_status s)
{
    switch (s) { case NVMTL_CF_OK: return "ok"; case NVMTL_CF_MISSING: return "missing"; case NVMTL_CF_SHORT: return "shorter than a footer";
                 case NVMTL_CF_NO_FOOTER: return "no footer (written by an older driver, or cut short)";
                 case NVMTL_CF_LENGTH: return "payload length does not match the file"; default: return "payload hash does not match"; }
}

/* Checks a file image; on NVMTL_CF_OK *payload_len is the payload's length (the payload is the file's first bytes). */
static inline nvmtl_cf_status nvmtl_cf_check(const uint8_t *file, size_t size, size_t *payload_len)
{
    if (size < NVMTL_CF_FOOTER) return NVMTL_CF_SHORT;
    const uint8_t *f = file + size - NVMTL_CF_FOOTER;
    uint32_t magic, len; uint64_t hash;
    memcpy(&magic, f, 4); memcpy(&len, f + 4, 4); memcpy(&hash, f + 8, 8);
    if (magic != NVMTL_CF_MAGIC) return NVMTL_CF_NO_FOOTER;
    if ((size_t)len != size - NVMTL_CF_FOOTER) return NVMTL_CF_LENGTH;
    if (nvmtl_cf_hash(file, len) != hash) return NVMTL_CF_HASH;
    if (payload_len) *payload_len = len;
    return NVMTL_CF_OK;
}

/* Reads and verifies `path`. Returns a malloc'd payload (caller frees) or NULL with *status set. A file that fails the
   check is removed so the next lookup translates it again; a file that simply is not there is left alone. */
static inline uint8_t *nvmtl_cf_read_impl(const char *path, size_t *payload_len, nvmtl_cf_status *status, int allow_unlink, int *open_errno)
{
    nvmtl_cf_status readStatus = NVMTL_CF_MISSING;
    uint8_t *fileBuf = NULL;
    size_t fileLen = 0;
    if (open_errno) *open_errno = 0;
    int fileFd = open(path, O_RDONLY | O_CLOEXEC);
    if (fileFd < 0) {
        if (open_errno) *open_errno = errno;
        if (status) *status = NVMTL_CF_MISSING;
        return NULL;
    }
    struct stat statBuf;
    if (!fstat(fileFd, &statBuf) && S_ISREG(statBuf.st_mode) && statBuf.st_size >= 0) {
        fileLen = (size_t)statBuf.st_size;
        fileBuf = (uint8_t *)malloc(fileLen ? fileLen : 1u);
        size_t bytesGot = 0;
        while (fileBuf && bytesGot < fileLen) {
            ssize_t readRes = read(fileFd, fileBuf + bytesGot, fileLen - bytesGot);
            if (readRes > 0) bytesGot += (size_t)readRes;
            else if (readRes < 0 && errno == EINTR) continue;
            else break;
        }
        if (fileBuf && bytesGot == fileLen) readStatus = nvmtl_cf_check(fileBuf, fileLen, payload_len);
        else readStatus = NVMTL_CF_SHORT;
    } else {
        readStatus = NVMTL_CF_SHORT;
    }
    close(fileFd);
    if (readStatus != NVMTL_CF_OK) {
        free(fileBuf);
        fileBuf = NULL;
        if (allow_unlink) unlink(path);
    }
    if (status) *status = readStatus;
    return fileBuf;
}
static inline uint8_t *nvmtl_cf_read(const char *path, size_t *payload_len, nvmtl_cf_status *status)
{
    return nvmtl_cf_read_impl(path, payload_len, status, 1, NULL);
}
static inline uint8_t *nvmtl_cf_read_ro(const char *path, size_t *payload_len, nvmtl_cf_status *status, int *open_errno)
{
    return nvmtl_cf_read_impl(path, payload_len, status, 0, open_errno);
}

/* Writes payload+footer to a temporary file beside `path`, flushes it, renames it into place. Returns 0, or an errno. */
/* A sandbox that refuses the flush (com.apple.WebKit.GPU denies fcntl F_FULLFSYNC and fsync) made every store in that
   process fail and its temporary file be removed: each WebKit GPU process started with an empty cache, spent >10 s
   translating its shaders, was killed by WebKit as unresponsive, and the next one started empty again. A refused flush
   is not a failed write: the file is still renamed into place. Durability is the only thing lost, and the footer already
   covers it - a file torn by a crash fails the length/hash check on read, is removed and translated again. After the
   first refusal this process stops asking, so the kernel files one sandbox report, not one per entry. */
static int nvmtl_cf_nosync;
static inline int nvmtl_cf_refused(int e) { return e == EPERM || e == EACCES || e == ENOTSUP; }
/* 0, or the errno of a flush that failed for a reason other than the sandbox refusing it. */
static inline int nvmtl_cf_flush(int fd)
{
    if (__atomic_load_n(&nvmtl_cf_nosync, __ATOMIC_RELAXED)) return 0;
    int ferr = 0;
#ifdef F_FULLFSYNC
    if (fcntl(fd, F_FULLFSYNC) != 0 && fsync(fd) != 0) ferr = errno;
#else
    if (fsync(fd) != 0) ferr = errno;
#endif
    if (ferr && nvmtl_cf_refused(ferr)) { __atomic_store_n(&nvmtl_cf_nosync, 1, __ATOMIC_RELAXED); return 0; }
    return ferr;
}
/* Writes the parts in order to a temporary file beside `path`, flushes it (nvmtl_cf_flush), renames it into place. */
static inline int nvmtl_cf_write_parts(const char *path, const void *const *parts, const size_t *sizes, int count)
{
    char tmp[1100];
    static unsigned seq;
    int k = snprintf(tmp, sizeof tmp, "%s.tmp-%d-%u", path, (int)getpid(), __atomic_fetch_add(&seq, 1, __ATOMIC_RELAXED));
    if (k <= 0 || (size_t)k >= sizeof tmp) return ENAMETOOLONG;
    int fd = open(tmp, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0644);
    if (fd < 0) return errno;
    int err = 0;
    for (int p = 0; p < count && !err; p++)
        for (size_t off = 0; off < sizes[p];) {
            ssize_t w = write(fd, (const uint8_t *)parts[p] + off, sizes[p] - off);
            if (w > 0) off += (size_t)w; else if (w < 0 && errno == EINTR) continue; else { err = errno ? errno : EIO; break; }
        }
    if (!err) err = nvmtl_cf_flush(fd);
    if (close(fd) != 0 && !err) err = errno;
    if (!err && rename(tmp, path) != 0) err = errno;
    if (err) unlink(tmp);
    return err;
}
static inline int nvmtl_cf_write(const char *path, const void *payload, size_t n)
{
    if (n > 0xffffffffu) return EFBIG;
    uint8_t foot[NVMTL_CF_FOOTER]; uint32_t magic = NVMTL_CF_MAGIC, len = (uint32_t)n; uint64_t h = nvmtl_cf_hash(payload, n);
    memcpy(foot, &magic, 4); memcpy(foot + 4, &len, 4); memcpy(foot + 8, &h, 8);
    const void *parts[2] = { payload, foot }; const size_t sizes[2] = { n, NVMTL_CF_FOOTER };
    return nvmtl_cf_write_parts(path, parts, sizes, 2);
}
/* The same write without a footer, for records whose own reader proves them (the library index, the key memo) and for
   files that are not cached at all. Foundation's -writeToFile: flushes non-empty files and fails when the sandbox
   refuses the flush (WebKit's GPU process: none of these were ever stored there). */
static inline int nvmtl_cf_write_raw(const char *path, const void *data, size_t n)
{
    const void *parts[1] = { data }; const size_t sizes[1] = { n };
    return nvmtl_cf_write_parts(path, parts, sizes, 1);
}
#endif
