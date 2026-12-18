// SPDX-License-Identifier: GPL-3.0-or-later
// PoorDS4 restarts for the next app launch (#194): stream PoorDS4.elf to the payload loader on
// loopback port 9021, the same loader port the elevation helper uses.
#include "poords4_restart.h"

#include "diagnostics.h"
#include "poords4_bridge.h"

#include <array>
#include <cerrno>
#include <cstdint>
#include <fcntl.h>
#include <string>
#include <unistd.h>

namespace
{

struct NetSockaddrIn
{
    std::uint8_t length;
    std::uint8_t family;
    std::uint16_t port;
    std::uint32_t address;
    std::uint16_t virtual_port;
    std::uint8_t zero[6];
};

extern "C"
{
    int sceNetConnect(int socket, const void* address, std::uint32_t address_length);
    int sceNetSend(int socket, const void* data, std::size_t length, int flags);
    int sceNetSetsockopt(int socket, int level, int option, const void* value, std::uint32_t size);
    int sceNetSocket(const char* name, int domain, int type, int protocol);
    int sceNetSocketClose(int socket);
}

bool send_all(int socket, const char* data, std::size_t length) noexcept
{
    while (length != 0)
    {
        const int moved = sceNetSend(socket, data, length, 0);
        if (moved <= 0 || static_cast<std::size_t>(moved) > length)
            return false;
        data += moved;
        length -= static_cast<std::size_t>(moved);
    }
    return true;
}

bool SendElf(const std::string& path, std::string* error, std::uint64_t* bytes)
{
    const int program = open(path.c_str(), O_RDONLY);
    if (program < 0)
    {
        *error = "open:" + std::to_string(errno);
        return false;
    }
    const int socket = sceNetSocket("poords4_restart", 2, 1, 6);
    if (socket < 0)
    {
        (void)close(program);
        *error = "socket";
        return false;
    }

    constexpr int kSocketLevel = 0xffff;
    constexpr int kConnectTimeoutUs = 5'000'000;
    constexpr int kIoTimeoutUs = 10'000'000;
    int connect_timeout = kConnectTimeoutUs;
    int io_timeout = kIoTimeoutUs;
    bool configured =
        sceNetSetsockopt(socket, kSocketLevel, 0x1109, &connect_timeout, sizeof(connect_timeout)) >=
        0;
    for (const int option : {0x1105, 0x1106})
        configured &=
            sceNetSetsockopt(socket, kSocketLevel, option, &io_timeout, sizeof(io_timeout)) >= 0;

    constexpr std::uint16_t port = static_cast<std::uint16_t>(Eden::PoorDS4::kLoaderPort);
    const NetSockaddrIn endpoint{sizeof(NetSockaddrIn),
                                 2,
                                 static_cast<std::uint16_t>((port << 8) | (port >> 8)),
                                 0x0100007f,
                                 0,
                                 {0}};
    bool sent = false;
    std::uint64_t total = 0;
    if (!configured)
    {
        *error = "setsockopt";
    }
    else if (sceNetConnect(socket, &endpoint, sizeof(endpoint)) < 0)
    {
        *error = "connect";
    }
    else
    {
        sent = true;
        std::array<char, 4096> buffer{};
        for (;;)
        {
            const auto count = read(program, buffer.data(), buffer.size());
            if (count == 0)
                break;
            if (count < 0)
            {
                *error = "read:" + std::to_string(errno);
                sent = false;
                break;
            }
            if (!send_all(socket, buffer.data(), static_cast<std::size_t>(count)))
            {
                *error = "send";
                sent = false;
                break;
            }
            total += static_cast<std::uint64_t>(count);
        }
        if (sent && total == 0)
        {
            *error = "empty";
            sent = false;
        }
    }

    (void)sceNetSocketClose(socket);
    (void)close(program);
    if (sent)
        *bytes = total;
    return sent;
}

} // namespace

void Eden::PoorDS4::RestartStoppedAtStart()
{
    (void)Eden::PoorDS4::Start(
        Eden::Report,
        [](const std::string& elf)
        {
            std::string error;
            std::uint64_t bytes = 0;
            if (SendElf(elf, &error, &bytes))
            {
                Eden::Report("poords4", ("EDEN_POORDS4_RESTART result=ok elf=" + elf +
                                         " bytes=" + std::to_string(bytes))
                                            .c_str());
                return true;
            }
            Eden::Report("poords4", ("EDEN_POORDS4_RESTART result=error elf=" + elf +
                                     " error=" + error)
                                        .c_str());
            return false;
        });
}
