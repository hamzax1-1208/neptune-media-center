/* Host-side stand-in for the PSP's file calls, so pure parsing code (src/mp4.c) can be tested on
 * a PC. Only what mp4.c uses. Put this folder FIRST on the include path: -Itools/hostshim */
#ifndef HOSTSHIM_PSPIOFILEMGR_H
#define HOSTSHIM_PSPIOFILEMGR_H
#include <fcntl.h>
#include <unistd.h>

#define PSP_O_RDONLY O_RDONLY
#define PSP_SEEK_SET SEEK_SET
#define PSP_SEEK_END SEEK_END

static inline int sceIoOpen(const char *p, int flags, int mode) { (void)mode; return open(p, flags); }
static inline int sceIoRead(int fd, void *b, unsigned n) { return (int)read(fd, b, n); }
static inline long long sceIoLseek(int fd, long long off, int whence) { return (long long)lseek(fd, (off_t)off, whence); }
static inline int sceIoClose(int fd) { return close(fd); }
#endif
