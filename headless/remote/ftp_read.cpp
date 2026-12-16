// SPDX-License-Identifier: GPL-3.0-or-later
// EglantinePS5 - The FTP read client of the catalog Lua host calls; see ftp_read.h.
// Copyright (C) 2026 BlackBearReloaded

#include "remote/ftp_read.h"

#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <utility>

#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

namespace Eden::Remote {
namespace {

// The longest wait between two asks of the tick.
constexpr int kWaitMs = 1000;
constexpr std::size_t kChunk = 65536;

#ifdef MSG_NOSIGNAL
constexpr int kSendFlags = MSG_NOSIGNAL;
#else
constexpr int kSendFlags = 0;
#endif

class Socket {
  public:
    Socket() = default;
    explicit Socket(int fd) : fd_(fd) {}
    Socket(Socket&& other) noexcept : fd_(other.fd_) { other.fd_ = -1; }
    Socket& operator=(Socket&& other) noexcept {
        if (this != &other) {
            Close();
            fd_ = other.fd_;
            other.fd_ = -1;
        }
        return *this;
    }
    Socket(const Socket&) = delete;
    Socket& operator=(const Socket&) = delete;
    ~Socket() { Close(); }

    int get() const { return fd_; }
    void Close() {
        if (fd_ >= 0) ::close(fd_);
        fd_ = -1;
    }

  private:
    int fd_ = -1;
};

struct Target {
    std::string host;
    std::string port = "21";
    std::string path = "/";
};

bool ParseUrl(const std::string& url, Target* target, std::string* error) {
    const std::string scheme = "ftp://";
    if (url.compare(0, scheme.size(), scheme) != 0) {
        *error = "the URL must start with ftp://";
        return false;
    }
    const std::size_t slash = url.find('/', scheme.size());
    const std::size_t authority_end = slash == std::string::npos ? url.size() : slash;
    const std::string authority = url.substr(scheme.size(), authority_end - scheme.size());
    if (slash != std::string::npos) target->path = url.substr(slash);
    const std::size_t colon = authority.rfind(':');
    target->host = colon == std::string::npos ? authority : authority.substr(0, colon);
    if (colon != std::string::npos) target->port = authority.substr(colon + 1);
    if (target->host.empty()) {
        *error = "the URL has no host";
        return false;
    }
    if (target->path.find_first_of("\r\n") != std::string::npos) {
        *error = "the path has a line break";
        return false;
    }
    return true;
}

bool WaitFor(int fd, short events, const FtpTick& tick, std::string* error) {
    for (;;) {
        if (!tick(error)) return false;
        pollfd watch{};
        watch.fd = fd;
        watch.events = events;
        const int ready = poll(&watch, 1, kWaitMs);
        if (ready > 0) return true;
        if (ready < 0 && errno != EINTR) {
            *error = "the FTP connection failed";
            return false;
        }
    }
}

bool Connect(const std::string& host, const std::string& port, const FtpTick& tick, Socket* out,
             std::string* error) {
    addrinfo hints{};
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    addrinfo* found = nullptr;
    if (getaddrinfo(host.c_str(), port.c_str(), &hints, &found) != 0 || found == nullptr) {
        *error = "the FTP server name is not known";
        return false;
    }
    Socket socket(::socket(found->ai_family, found->ai_socktype, found->ai_protocol));
    bool connected = false;
    if (socket.get() >= 0) {
        const int flags = fcntl(socket.get(), F_GETFL, 0);
        (void)fcntl(socket.get(), F_SETFL, flags | O_NONBLOCK);
#ifdef SO_NOSIGPIPE
        const int on = 1;
        (void)setsockopt(socket.get(), SOL_SOCKET, SO_NOSIGPIPE, &on, sizeof(on));
#endif
        if (::connect(socket.get(), found->ai_addr, found->ai_addrlen) == 0) {
            connected = true;
        } else if (errno == EINPROGRESS) {
            if (!WaitFor(socket.get(), POLLOUT, tick, error)) {
                freeaddrinfo(found);
                return false;
            }
            int failed = 0;
            socklen_t length = sizeof(failed);
            connected = getsockopt(socket.get(), SOL_SOCKET, SO_ERROR, &failed, &length) == 0 && failed == 0;
        }
    }
    freeaddrinfo(found);
    if (!connected) {
        *error = "the FTP server did not accept the connection";
        return false;
    }
    *out = std::move(socket);
    return true;
}

bool SendAll(int fd, const std::string& text, const FtpTick& tick, std::string* error) {
    std::size_t done = 0;
    while (done < text.size()) {
        const ssize_t sent = send(fd, text.data() + done, text.size() - done, kSendFlags);
        if (sent > 0) {
            done += static_cast<std::size_t>(sent);
            continue;
        }
        if (sent < 0 && (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR)) {
            if (!WaitFor(fd, POLLOUT, tick, error)) return false;
            continue;
        }
        *error = "the FTP connection closed while sending";
        return false;
    }
    return true;
}

// The next bytes of fd; 0 at the end of the stream.
bool RecvSome(int fd, char* buffer, std::size_t size, const FtpTick& tick, std::size_t* got, std::string* error) {
    for (;;) {
        if (!WaitFor(fd, POLLIN, tick, error)) return false;
        const ssize_t received = recv(fd, buffer, size, 0);
        if (received >= 0) {
            *got = static_cast<std::size_t>(received);
            return true;
        }
        if (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR) continue;
        *error = "the FTP connection failed";
        return false;
    }
}

bool IsReplyCode(const std::string& line) {
    return line.size() >= 3 && line[0] >= '0' && line[0] <= '9' && line[1] >= '0' && line[1] <= '9' &&
           line[2] >= '0' && line[2] <= '9';
}

class Control {
  public:
    Control(Socket socket, const FtpTick& tick) : socket_(std::move(socket)), tick_(tick) {}

    // The next reply: its code, and its last line. A multi-line reply ends with its code and a space.
    bool Reply(int* code, std::string* text, std::string* error) {
        std::string reply_code;
        for (;;) {
            const std::size_t end = pending_.find('\n');
            if (end == std::string::npos) {
                char buffer[1024];
                std::size_t got = 0;
                if (!RecvSome(socket_.get(), buffer, sizeof(buffer), tick_, &got, error)) return false;
                if (got == 0) {
                    *error = "the FTP server closed the connection";
                    return false;
                }
                pending_.append(buffer, got);
                continue;
            }
            std::string line = pending_.substr(0, end);
            pending_.erase(0, end + 1);
            if (!line.empty() && line.back() == '\r') line.pop_back();
            if (reply_code.empty()) {
                if (!IsReplyCode(line)) {
                    *error = "the FTP server sent a reply without a code";
                    return false;
                }
                reply_code = line.substr(0, 3);
            }
            const bool last = line.compare(0, 3, reply_code) == 0 && (line.size() == 3 || line[3] == ' ');
            if (!last) continue;
            *code = std::atoi(reply_code.c_str());
            *text = line;
            return true;
        }
    }

    bool Command(const std::string& line, int* code, std::string* text, std::string* error) {
        return SendAll(socket_.get(), line + "\r\n", tick_, error) && Reply(code, text, error);
    }

    int fd() const { return socket_.get(); }
    const FtpTick& tick() const { return tick_; }

  private:
    Socket socket_;
    const FtpTick& tick_;
    std::string pending_;
};

bool SignIn(Control& control, const FtpLogin& login, std::string* error) {
    int code = 0;
    std::string text;
    if (!control.Reply(&code, &text, error)) return false;
    if (code != 220) {
        *error = "the FTP server did not greet: " + text;
        return false;
    }
    if (!control.Command("USER " + login.user, &code, &text, error)) return false;
    if (code == 331 && !control.Command("PASS " + login.password, &code, &text, error)) return false;
    if (code != 230 && code != 202) {
        *error = "the FTP server refused the login: " + text;
        return false;
    }
    return true;
}

bool SetBinary(Control& control, std::string* error) {
    int code = 0;
    std::string text;
    if (!control.Command("TYPE I", &code, &text, error)) return false;
    if (code != 200) {
        *error = "the FTP server did not set binary transfers: " + text;
        return false;
    }
    return true;
}

// The port of a "227 Entering Passive Mode (h1,h2,h3,h4,p1,p2)" reply, or -1.
int PassivePort(const std::string& text) {
    const std::size_t open = text.find('(');
    if (open == std::string::npos) return -1;
    int numbers[6] = {};
    if (std::sscanf(text.c_str() + open + 1, "%d,%d,%d,%d,%d,%d", &numbers[0], &numbers[1], &numbers[2],
                    &numbers[3], &numbers[4], &numbers[5]) != 6)
        return -1;
    const int port = numbers[4] * 256 + numbers[5];
    return port > 0 && port < 65536 ? port : -1;
}

// The data connection of PASV. It goes to the control connection's host: a NAT can give the reply
// a private address.
bool OpenData(Control& control, const std::string& host, Socket* data, std::string* error) {
    int code = 0;
    std::string text;
    if (!control.Command("PASV", &code, &text, error)) return false;
    const int port = PassivePort(text);
    if (code != 227 || port < 0) {
        *error = "the FTP server did not enter passive mode: " + text;
        return false;
    }
    return Connect(host, std::to_string(port), control.tick(), data, error);
}

// Sends each chunk of the data connection to the sink until the server closes it.
bool Drain(int fd, const FtpTick& tick, const FtpSink& sink, std::string* error) {
    std::vector<char> buffer(kChunk);
    for (;;) {
        std::size_t got = 0;
        if (!RecvSome(fd, buffer.data(), buffer.size(), tick, &got, error)) return false;
        if (got == 0) return true;
        if (!sink(buffer.data(), got, error)) return false;
    }
}

// One line of a Unix-style listing, such as "drwxr-xr-x 2 ftp ftp 4096 Dec 15 12:00 name". The name keeps its spaces.
bool ParseListLine(const std::string& line, FtpEntry* entry) {
    if (line.empty() || (line[0] != '-' && line[0] != 'd' && line[0] != 'l')) return false;
    std::size_t at = 0;
    std::string size_text;
    for (int field = 0; field < 8; ++field) {
        while (at < line.size() && line[at] == ' ') ++at;
        const std::size_t start = at;
        while (at < line.size() && line[at] != ' ') ++at;
        if (start == at) return false;
        if (field == 4) size_text = line.substr(start, at - start);
    }
    while (at < line.size() && line[at] == ' ') ++at;
    std::string name = line.substr(at);
    if (line[0] == 'l') {
        const std::size_t arrow = name.find(" -> ");
        if (arrow != std::string::npos) name.erase(arrow);
    }
    if (name.empty() || name == "." || name == "..") return false;
    entry->name = name;
    entry->dir = line[0] == 'd';
    entry->size = entry->dir ? 0 : std::strtoull(size_text.c_str(), nullptr, 10);
    return true;
}

} // namespace

bool FtpListFolder(const std::string& url, const FtpLogin& login, const FtpTick& tick,
                   std::vector<FtpEntry>* entries, std::string* error) {
    Target target;
    if (!ParseUrl(url, &target, error)) return false;
    Socket control_socket;
    if (!Connect(target.host, target.port, tick, &control_socket, error)) return false;
    Control control(std::move(control_socket), tick);
    if (!SignIn(control, login, error) || !SetBinary(control, error)) return false;
    Socket data;
    if (!OpenData(control, target.host, &data, error)) return false;
    int code = 0;
    std::string text;
    if (!control.Command("LIST " + target.path, &code, &text, error)) return false;
    if (code < 100 || code >= 400) {
        *error = "the FTP server could not list the folder: " + text;
        return false;
    }
    std::string listing;
    const FtpSink collect = [&listing](const void* bytes, std::size_t size, std::string*) {
        listing.append(static_cast<const char*>(bytes), size);
        return true;
    };
    if (!Drain(data.get(), tick, collect, error)) return false;
    data.Close();
    if (!control.Reply(&code, &text, error)) return false;
    if (code >= 300) {
        *error = "the FTP server did not finish the listing: " + text;
        return false;
    }
    entries->clear();
    std::size_t start = 0;
    while (start < listing.size()) {
        std::size_t end = listing.find('\n', start);
        if (end == std::string::npos) end = listing.size();
        std::string line = listing.substr(start, end - start);
        if (!line.empty() && line.back() == '\r') line.pop_back();
        FtpEntry entry;
        if (ParseListLine(line, &entry)) entries->push_back(entry);
        start = end + 1;
    }
    return true;
}

bool FtpReadFile(const std::string& url, const FtpLogin& login, std::uint64_t offset, const FtpTick& tick,
                 const FtpSink& sink, std::string* error) {
    Target target;
    if (!ParseUrl(url, &target, error)) return false;
    Socket control_socket;
    if (!Connect(target.host, target.port, tick, &control_socket, error)) return false;
    Control control(std::move(control_socket), tick);
    if (!SignIn(control, login, error) || !SetBinary(control, error)) return false;
    int code = 0;
    std::string text;
    if (!control.Command("SIZE " + target.path, &code, &text, error)) return false;
    if (code == 213) {
        const std::uint64_t size = std::strtoull(text.c_str() + 4, nullptr, 10);
        if (offset > size) {
            *error = "the offset is past the end of the file";
            return false;
        }
    }
    Socket data;
    if (!OpenData(control, target.host, &data, error)) return false;
    if (offset > 0) {
        if (!control.Command("REST " + std::to_string(offset), &code, &text, error)) return false;
        if (code != 350) {
            *error = "the FTP server cannot resume the file: " + text;
            return false;
        }
    }
    if (!control.Command("RETR " + target.path, &code, &text, error)) return false;
    if (code < 100 || code >= 400) {
        *error = "the FTP server could not send the file: " + text;
        return false;
    }
    if (!Drain(data.get(), tick, sink, error)) return false;
    data.Close();
    if (!control.Reply(&code, &text, error)) return false;
    if (code >= 300) {
        *error = "the FTP server did not finish the file: " + text;
        return false;
    }
    return true;
}

} // namespace Eden::Remote
