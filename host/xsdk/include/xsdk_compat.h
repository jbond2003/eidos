/*
 * host/xsdk/include/xsdk_compat.h -- included before every host file of the
 * Xbox 360 build (-include): what xsdk's C library (newlib) lacks.
 */
#ifndef HOST_XSDK_COMPAT_H
#define HOST_XSDK_COMPAT_H

/* No signals: wasm2c's runtime saves no signal mask, so the plain jumps are
 * the same thing (the Switch's header does the same). */
#include <setjmp.h>
#define sigsetjmp(buf, save) setjmp(buf)
#define siglongjmp(buf, val) longjmp(buf, val)

/* No links on the console's drives (xsdk docs/GUIDE.md, "Files and paths"),
 * so a link's own status is the file's. */
#define lstat(path, st) stat(path, st)

/* No SIGPIPE to keep a send from raising. */
#define MSG_NOSIGNAL 0

#endif
