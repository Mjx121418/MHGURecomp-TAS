#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
typedef SOCKET NativeSocket;
typedef int SocketLength;
typedef WSAPOLLFD PollSocket;
#define poll_socket WSAPoll
#define close_socket closesocket
#define socket_error WSAGetLastError()
#define SOCKET_INTERRUPTED WSAEINTR
#define SOCKET_INVALID_ADDRESS WSAEINVAL
#else
#include <arpa/inet.h>
#include <errno.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>
typedef int NativeSocket;
typedef socklen_t SocketLength;
typedef struct pollfd PollSocket;
#define INVALID_SOCKET (-1)
#define poll_socket poll
#define close_socket close
#define socket_error errno
#define SOCKET_INTERRUPTED EINTR
#define SOCKET_INVALID_ADDRESS EINVAL
#endif

#include <limits.h>
#include "tas_socket.h"

static int start_sockets(void) {
#ifdef _WIN32
    WSADATA data;
    return WSAStartup(MAKEWORD(2, 2), &data);
#else
    return 0;
#endif
}

static void stop_sockets(void) {
#ifdef _WIN32
    WSACleanup();
#endif
}

void tas_socket_close(TasSocket socket) {
    close_socket((NativeSocket)socket);
    stop_sockets();
}

static TasSocket open_tcp(int *error) {
    *error = start_sockets();
    if (*error) return TAS_SOCKET_INVALID;
#ifdef _WIN32
    NativeSocket fd = WSASocketW(AF_INET, SOCK_STREAM, IPPROTO_TCP, NULL, 0,
                                 WSA_FLAG_OVERLAPPED | WSA_FLAG_NO_HANDLE_INHERIT);
#else
    NativeSocket fd = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
#endif
    if (fd == INVALID_SOCKET) {
        *error = socket_error;
        stop_sockets();
        return TAS_SOCKET_INVALID;
    }
    return (TasSocket)fd;
}

TasSocket tas_socket_listen_loopback(uint16_t *port, int *error) {
    TasSocket socket = open_tcp(error);
    if (socket == TAS_SOCKET_INVALID) return socket;
    NativeSocket fd = (NativeSocket)socket;
    struct sockaddr_in address = {.sin_family = AF_INET, .sin_addr.s_addr = htonl(INADDR_LOOPBACK)};
#ifdef __APPLE__
    address.sin_len = sizeof address;
#endif
    SocketLength size = sizeof address;
    if (bind(fd, (struct sockaddr *)&address, size) || listen(fd, 2) ||
        getsockname(fd, (struct sockaddr *)&address, &size)) {
        *error = socket_error;
        tas_socket_close(socket);
        return TAS_SOCKET_INVALID;
    }
    *port = ntohs(address.sin_port);
    return socket;
}

static void configure_connected(NativeSocket fd) {
    int one = 1;
    setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, (const char *)&one, sizeof one);
#ifdef SO_NOSIGPIPE
    setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, (const char *)&one, sizeof one);
#endif
}

TasSocket tas_socket_connect_ipv4(const char *host, uint16_t port, int *error) {
    TasSocket socket = open_tcp(error);
    if (socket == TAS_SOCKET_INVALID) return socket;
    struct sockaddr_in address = {.sin_family = AF_INET, .sin_port = htons(port)};
#ifdef __APPLE__
    address.sin_len = sizeof address;
#endif
    if (inet_pton(AF_INET, host, &address.sin_addr) != 1) *error = SOCKET_INVALID_ADDRESS;
    else if (connect((NativeSocket)socket, (struct sockaddr *)&address, sizeof address)) *error = socket_error;
    else {
        configure_connected((NativeSocket)socket);
        return socket;
    }
    tas_socket_close(socket);
    return TAS_SOCKET_INVALID;
}

static bool set_timeout(NativeSocket fd, int option, int milliseconds) {
#ifdef _WIN32
    DWORD timeout = (DWORD)milliseconds;
#else
    struct timeval timeout = {milliseconds / 1000, (milliseconds % 1000) * 1000};
#endif
    return setsockopt(fd, SOL_SOCKET, option, (const char *)&timeout, sizeof timeout) == 0;
}

bool tas_socket_set_read_timeout(TasSocket socket, int milliseconds, int *error) {
    if (set_timeout((NativeSocket)socket, SO_RCVTIMEO, milliseconds)) return true;
    *error = socket_error;
    return false;
}

TasSocket tas_socket_accept(TasSocket listener, int milliseconds, int *error) {
    *error = 0;
    PollSocket watch = {.fd = (NativeSocket)listener, .events = POLLIN};
    int ready = poll_socket(&watch, 1, milliseconds);
    if (ready <= 0) {
        if (ready < 0 && socket_error != SOCKET_INTERRUPTED) *error = socket_error;
        return TAS_SOCKET_INVALID;
    }
    NativeSocket peer = accept(watch.fd, NULL, NULL);
    if (peer == INVALID_SOCKET) {
        int code = socket_error;
        if (code != SOCKET_INTERRUPTED) *error = code;
        return TAS_SOCKET_INVALID;
    }
    // The peer outlives the listener, so it needs its own Winsock reference.
    *error = start_sockets();
    if (*error) {
        close_socket(peer);
        return TAS_SOCKET_INVALID;
    }
    configure_connected(peer);
    if (!set_timeout(peer, SO_RCVTIMEO, 4000) || !set_timeout(peer, SO_SNDTIMEO, 4000)) {
        *error = socket_error;
        tas_socket_close((TasSocket)peer);
        return TAS_SOCKET_INVALID;
    }
    return (TasSocket)peer;
}

static bool timeout_error(int error) {
#ifdef _WIN32
    return error == WSAETIMEDOUT || error == WSAEWOULDBLOCK;
#else
    return error == EAGAIN || error == EWOULDBLOCK;
#endif
}

TasSocketResult tas_socket_read(TasSocket socket, void *data, size_t size, int *error) {
    char *bytes = data;
    while (size) {
        int count = size > INT_MAX ? INT_MAX : (int)size;
        int received = (int)recv((NativeSocket)socket, bytes, count, 0);
        if (received <= 0) {
            if (!received) return TAS_SOCKET_CLOSED;
            int code = socket_error;
            if (code == SOCKET_INTERRUPTED) continue;
            *error = code;
            return timeout_error(code) ? TAS_SOCKET_TIMEOUT : TAS_SOCKET_ERROR;
        }
        bytes += received;
        size -= (size_t)received;
    }
    return TAS_SOCKET_OK;
}

TasSocketResult tas_socket_write(TasSocket socket, const void *data, size_t size, int *error) {
    const char *bytes = data;
#ifdef MSG_NOSIGNAL
    const int flags = MSG_NOSIGNAL;
#else
    const int flags = 0;
#endif
    while (size) {
        int count = size > INT_MAX ? INT_MAX : (int)size;
        int written = (int)send((NativeSocket)socket, bytes, count, flags);
        if (written <= 0) {
            if (!written) return TAS_SOCKET_CLOSED;
            int code = socket_error;
            if (code == SOCKET_INTERRUPTED) continue;
            *error = code;
            return TAS_SOCKET_ERROR;
        }
        bytes += written;
        size -= (size_t)written;
    }
    return TAS_SOCKET_OK;
}
