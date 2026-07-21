/**************************************************************************/
/*  sys/un.h (Horizon shim)                                               */
/*                                                                        */
/*  libnx has no Unix-domain sockets. This shim only lets the generic     */
/*  unix socket code compile; socket(AF_UNIX, ...) fails at runtime and   */
/*  the error propagates to the (explicitly unix://) caller.              */
/**************************************************************************/

#pragma once

#include <sys/socket.h>

#ifndef AF_UNIX
#define AF_UNIX 1
#endif

struct sockaddr_un {
	sa_family_t sun_family;
	char sun_path[108];
};
