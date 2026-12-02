/* The i386 userspace shim uses the existing Chiffon syscall numbers over int 0x80. */
#include "../x86_64/sysnum.h"
#undef SYS_arch_prctl
#undef CLONE_CTID_ARG
#undef CLONE_TLS_ARG
#define CLONE_CTID_ARG(a3, a4) (a4)
#define CLONE_TLS_ARG(a3, a4) (a3)
