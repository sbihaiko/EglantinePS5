/* EglantinePS5: libsmb2 5.0.0's configuration for the SMB client (headless/remote/smb_read.cpp, #168).
 * The PS5 branch follows third_party/libnfs/config_ps5.h: the console's C library is BSD-like, and its
 * getaddrinfo resolves numeric addresses only. The host branch follows libsmb2's include/apple/config.h.
 * Kerberos (HAVE_LIBKRB5) is off on both: SMB clients here authenticate with NTLM. */
#ifndef EDEN_LIBSMB2_CONFIG_H
#define EDEN_LIBSMB2_CONFIG_H

/* Whether or not TCP sockets should be allowed to linger after closure. */
#define CONFIGURE_OPTION_TCP_LINGER 1

#define HAVE_ADDRINFO 1
#define HAVE_ARPA_INET_H 1
#define HAVE_ERRNO_H 1
#define HAVE_FCNTL_H 1
#define HAVE_INTTYPES_H 1
#define HAVE_LINGER 1
#define HAVE_NETDB_H 1
#define HAVE_NETINET_IN_H 1
#define HAVE_NETINET_TCP_H 1
#define HAVE_POLL_H 1
#define HAVE_SOCKADDR_STORAGE 1
#define HAVE_STDINT_H 1
#define HAVE_STDIO_H 1
#define HAVE_STDLIB_H 1
#define HAVE_STRINGS_H 1
#define HAVE_STRING_H 1
#define HAVE_SYS_ERRNO_H 1
#define HAVE_SYS_FCNTL_H 1
#define HAVE_SYS_IOCTL_H 1
#define HAVE_SYS_POLL_H 1
#define HAVE_SYS_SOCKET_H 1
#define HAVE_SYS_STAT_H 1
#define HAVE_SYS_TIME_H 1
#define HAVE_SYS_TYPES_H 1
#define HAVE_SYS_UIO_H 1
#define HAVE_SYS_UNISTD_H 1
#define HAVE_TIME_H 1
#define HAVE_UNISTD_H 1
#define STDC_HEADERS 1

#if defined(__PROSPERO__) || defined(__APPLE__)
/* Whether sockaddr struct has sa_len. */
#define HAVE_SOCKADDR_LEN 1
#define HAVE_SOCK_SIN_LEN 1
#endif

#define PACKAGE_VERSION "5.0.0"
#define VERSION "5.0.0"

#ifndef _U_
#define _U_ __attribute__((unused))
#endif

#endif
