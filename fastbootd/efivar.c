/* gk3-fastbootd：Boot Loader Interface 变量（efivarfs）的读写，"Other systems"与关机时撤销预置的 OneShot 用（规格 8.11、9.1、9.2）。
 *
 * 文件 <目录>/<名字>-4a67b082-0a4c-41cf-b6c7-440b29bb8c4f（厂商 GUID 同 systemd-boot 与 Visor），内容 = 4 字节小端属性
 * + 数据；字符串数据为 UTF-16LE、以 00 00 结尾。我们写的变量一律 NV|BS|RT（0x7）。
 * 写法照规格 9.1（与 boot_control HAL 的 EfiVars::Write 同一套）：
 *   1. 文件已存在：open(O_RDONLY)、FS_IOC_GETFLAGS，带 immutable 时清掉再 FS_IOC_SETFLAGS（LOADER GUID 的变量不在内核的
 *      可删除名单里，新建与已有的文件都带 S_IMMUTABLE；清它要 CAP_LINUX_IMMUTABLE）；
 *   2. open(O_WRONLY|O_CREAT|O_CLOEXEC, 0644)，一次 write() 写入"属性 + 数据"全部字节，返回值必须等于总长
 *      （efivarfs 一次 write 就是一次 SetVariable，分几次写会变成几个变量值）；
 *   3. 重新读出，比对属性低 3 位与数据；
 *   4. 第 1 步清掉的 immutable 设回去（新建的文件由 efivarfs 自己带上）。
 * 不支持这两个 ioctl 的文件系统（主机测试用的普通目录）当作没有 immutable。 */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <linux/fs.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <unistd.h>

#include "fbd.h"

#define LOADER_GUID "4a67b082-0a4c-41cf-b6c7-440b29bb8c4f"
#define ATTR_NV_BS_RT 0x7u

static void seterr(char *err, size_t n, const char *fmt, ...) __attribute__((format(printf, 3, 4)));
static void seterr(char *err, size_t n, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(err, n, fmt, ap);
    va_end(ap);
}

/* immutable 位：读 / 改。不支持（ENOTTY / EOPNOTSUPP / EINVAL）返回 1 = 当作没有这一位 */
static int get_flags(int fd, int *flags)
{
    if (ioctl(fd, FS_IOC_GETFLAGS, flags) == 0)
        return 0;
    return errno == ENOTTY || errno == EOPNOTSUPP || errno == EINVAL ? 1 : -1;
}

static int set_immutable(const char *path, bool on, char *err, size_t err_len)
{
    int fd = open(path, O_RDONLY | O_CLOEXEC), flags = 0, r;
    if (fd < 0) {
        seterr(err, err_len, "open %s: %s", path, strerror(errno));
        return -1;
    }
    r = get_flags(fd, &flags);
    if (r == 0 && !!(flags & FS_IMMUTABLE_FL) != on) {
        flags = on ? flags | FS_IMMUTABLE_FL : flags & ~FS_IMMUTABLE_FL;
        r = ioctl(fd, FS_IOC_SETFLAGS, &flags) ? -1 : 0;
    }
    if (r < 0)
        seterr(err, err_len, "%s the immutable flag of %s: %s", on ? "set" : "clear", path, strerror(errno));
    close(fd);
    return r < 0 ? -1 : 0;
}

int fb_efivar_set_str(const char *dir, const char *name, const char *val, char *err, size_t err_len)
{
    char path[512];
    uint8_t buf[4 + 2 * 128], back[sizeof(buf) + 16];
    size_t n = strlen(val), len = 4 + 2 * (n + 1), got = 0;
    bool was_immutable = false;
    int fd, flags = 0;
    ssize_t w;

    if (n >= 128) {
        seterr(err, err_len, "value of %s is too long", name);
        return -1;
    }
    snprintf(path, sizeof(path), "%s/%s-" LOADER_GUID, dir, name);
    buf[0] = ATTR_NV_BS_RT, buf[1] = buf[2] = buf[3] = 0;
    for (size_t i = 0; i <= n; i++) {
        buf[4 + 2 * i] = (uint8_t)val[i];
        buf[5 + 2 * i] = 0;
    }
    /* 1. 已存在：清 immutable */
    fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd >= 0) {
        int r = get_flags(fd, &flags);
        close(fd);
        if (r < 0) {
            seterr(err, err_len, "read the flags of %s: %s", path, strerror(errno));
            return -1;
        }
        if (r == 0 && (flags & FS_IMMUTABLE_FL)) {
            if (set_immutable(path, false, err, err_len))
                return -1;
            was_immutable = true;
        }
    } else if (errno != ENOENT) {
        seterr(err, err_len, "open %s: %s", path, strerror(errno));
        return -1;
    }
    /* 2. 一次 write */
    fd = open(path, O_WRONLY | O_CREAT | O_CLOEXEC, 0644);
    if (fd < 0) {
        seterr(err, err_len, "create %s: %s", path, strerror(errno));
        goto restore;
    }
    w = write(fd, buf, len);
    if (w != (ssize_t)len) {
        seterr(err, err_len, "write %s: %s", path, w < 0 ? strerror(errno) : "short write");
        close(fd);
        goto restore;
    }
    if (close(fd)) {
        seterr(err, err_len, "close %s: %s", path, strerror(errno));
        goto restore;
    }
    /* 3. 读回 */
    fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) {
        seterr(err, err_len, "re-open %s: %s", path, strerror(errno));
        goto restore;
    }
    for (;;) {
        ssize_t r = read(fd, back + got, sizeof(back) - got);
        if (r < 0 && errno == EINTR)
            continue;
        if (r <= 0)
            break;
        got += (size_t)r;
        if (got == sizeof(back))
            break;
    }
    close(fd);
    if (got != len || (back[0] & 7u) != ATTR_NV_BS_RT || memcmp(back + 4, buf + 4, len - 4)) {
        seterr(err, err_len, "read-back of %s does not match what was written (%zu bytes, attributes 0x%x)", path,
               got, got >= 4 ? (unsigned)back[0] | (unsigned)back[1] << 8 | (unsigned)back[2] << 16 |
                                   (unsigned)back[3] << 24
                             : 0u);
        goto restore;
    }
    /* 4. 设回 immutable */
    if (was_immutable && set_immutable(path, true, err, err_len))
        fb_log("efivar: %s", err);       /* 值已写好、读回一致：只记日志 */
    fb_log("efivar: %s=%s written (attributes 0x%x, read back OK)", name, val, ATTR_NV_BS_RT);
    return 0;
restore:
    if (was_immutable) {
        char e2[300];
        if (set_immutable(path, true, e2, sizeof(e2)))
            fb_log("efivar: %s", e2);
    }
    return -1;
}

int fb_efivar_get(const char *dir, const char *name, uint8_t *data, size_t cap, size_t *len, char *err, size_t err_len)
{
    char path[512];
    uint8_t buf[4 + 2 * 256 + 1];
    size_t got = 0;
    int fd;

    snprintf(path, sizeof(path), "%s/%s-" LOADER_GUID, dir, name);
    fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) {
        if (errno == ENOENT)
            return 0;
        seterr(err, err_len, "open %s: %s", path, strerror(errno));
        return -1;
    }
    for (;;) {
        ssize_t r = read(fd, buf + got, sizeof(buf) - got);
        if (r < 0 && errno == EINTR)
            continue;
        if (r < 0) {
            seterr(err, err_len, "read %s: %s", path, strerror(errno));
            close(fd);
            return -1;
        }
        if (r == 0)
            break;
        got += (size_t)r;
        if (got == sizeof(buf))
            break;
    }
    close(fd);
    /* 属性之后至少要有一个 UTF-16 字符的位置；超过 256 个字符的值我们不认（条目 ID 远短于此） */
    if (got < 4 + 2 || got == sizeof(buf) || got - 4 > cap) {
        seterr(err, err_len, "%s has an unexpected size (%zu bytes)", path, got);
        return -1;
    }
    memcpy(data, buf + 4, got - 4);
    *len = got - 4;
    return 1;
}

int fb_efivar_delete(const char *dir, const char *name, char *err, size_t err_len)
{
    char path[512];
    struct stat st;

    snprintf(path, sizeof(path), "%s/%s-" LOADER_GUID, dir, name);
    if (stat(path, &st)) {
        if (errno == ENOENT)
            return 0;
        seterr(err, err_len, "stat %s: %s", path, strerror(errno));
        return -1;
    }
    /* LOADER GUID 的变量带 S_IMMUTABLE（内核的可删除名单里没有它），unlink 之前先清掉 */
    if (set_immutable(path, false, err, err_len))
        return -1;
    if (unlink(path)) {
        seterr(err, err_len, "unlink %s: %s", path, strerror(errno));
        char e2[300];
        if (set_immutable(path, true, e2, sizeof(e2)))
            fb_log("efivar: %s", e2);
        return -1;
    }
    /* efivarfs 的 unlink 就是一次 SetVariable(…, 0)：再 stat 一次，确认它真的不在了 */
    if (!stat(path, &st)) {
        seterr(err, err_len, "%s is still there after unlink", path);
        return -1;
    }
    fb_log("efivar: %s deleted", name);
    return 0;
}
