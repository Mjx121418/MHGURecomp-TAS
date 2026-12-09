#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

// A native TCP socket widened to hold either a POSIX descriptor or a Winsock SOCKET.
typedef intptr_t TasSocket;

enum { TAS_SOCKET_INVALID = -1 };

typedef enum {
    TAS_SOCKET_OK,
    TAS_SOCKET_CLOSED,
    TAS_SOCKET_TIMEOUT,
    TAS_SOCKET_ERROR,
} TasSocketResult;

TasSocket tas_socket_listen_loopback(uint16_t *port, int *error);
TasSocket tas_socket_connect_ipv4(const char *host, uint16_t port, int *error);
// Returns TAS_SOCKET_INVALID with a zero error if the wait ends without a connection.
TasSocket tas_socket_accept(TasSocket listener, int milliseconds, int *error);
bool tas_socket_set_read_timeout(TasSocket socket, int milliseconds, int *error);
TasSocketResult tas_socket_read(TasSocket socket, void *data, size_t size, int *error);
TasSocketResult tas_socket_write(TasSocket socket, const void *data, size_t size, int *error);
void tas_socket_close(TasSocket socket);

#ifdef __cplusplus
}
#endif
