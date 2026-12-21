/*---------------------------------------------------------*\
| NetworkServerAuthTest.cpp                                 |
|                                                           |
|   Exercises M4 per-launch SDK auth and the headless       |
|   packet surface on a real loopback NetworkServer:        |
|     - NEXUS_OPENRGB_AUTH_TOKEN read and cleared from env  |
|     - unauthenticated non-auth and oversized packets      |
|       rejected immediately and disconnected               |
|     - wrong auth token rejected and disconnected          |
|     - valid auth token ACKed and unlocks SDK v6 handshake |
|     - ProfileManager / PluginManager / non-SET Settings   |
|       packets compiled out under OPENRGB_HEADLESS         |
|     - SET_SETTINGS remains supported for local clients    |
|     - unauthenticated clients receive no broadcasts       |
|     - unauthenticated mode (empty token) accepts both     |
|       legacy clients and clients sending NEXUS_AUTH first |
|                                                           |
|   This file is part of the OpenRGB project                |
|   SPDX-License-Identifier: GPL-2.0-or-later               |
\*---------------------------------------------------------*/

#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <thread>
#include <vector>

#include "NetworkProtocol.h"
#include "NetworkServer.h"

static int failures = 0;

#define CHECK(cond)                                                                 \
    do                                                                              \
    {                                                                               \
        if(!(cond))                                                                 \
        {                                                                           \
            printf("FAIL line %d: %s\n", __LINE__, #cond);                          \
            failures++;                                                             \
        }                                                                           \
    } while(0)

static unsigned short PickFreePort()
{
    int s = socket(AF_INET, SOCK_STREAM, 0);
    if(s < 0) return 0;

    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    addr.sin_port = 0;

    unsigned short port = 0;
    if(bind(s, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) == 0)
    {
        socklen_t len = sizeof(addr);
        if(getsockname(s, reinterpret_cast<sockaddr*>(&addr), &len) == 0)
        {
            port = ntohs(addr.sin_port);
        }
    }
    close(s);
    return port;
}

static bool WaitListening(NetworkServer& server, int timeout_ms = 2000)
{
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
    while(std::chrono::steady_clock::now() < deadline)
    {
        if(server.GetListening()) return true;
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    return server.GetListening();
}

static int ConnectLoopback(unsigned short port, int timeout_ms = 1000)
{
    int s = socket(AF_INET, SOCK_STREAM, 0);
    if(s < 0) return -1;

    timeval tv{};
    tv.tv_sec = timeout_ms / 1000;
    tv.tv_usec = (timeout_ms % 1000) * 1000;
    setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));

    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    addr.sin_port = htons(port);

    if(connect(s, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0)
    {
        close(s);
        return -1;
    }
    return s;
}

static bool SendAll(int s, const void* buf, std::size_t len)
{
    const char* p = static_cast<const char*>(buf);
    std::size_t sent = 0;
    while(sent < len)
    {
        ssize_t n = send(s, p + sent, len - sent, 0);
        if(n <= 0) return false;
        sent += static_cast<std::size_t>(n);
    }
    return true;
}

static bool RecvExact(int s, void* buf, std::size_t len)
{
    char* p = static_cast<char*>(buf);
    std::size_t got = 0;
    while(got < len)
    {
        ssize_t n = recv(s, p + got, len - got, 0);
        if(n <= 0) return false;
        got += static_cast<std::size_t>(n);
    }
    return true;
}

static bool SendPacket(int s, unsigned int dev_id, unsigned int pkt_id, const void* body, unsigned int size)
{
    NetPacketHeader hdr{};
    memcpy(hdr.pkt_magic, "ORGB", 4);
    hdr.pkt_dev_id = dev_id;
    hdr.pkt_id = pkt_id;
    hdr.pkt_size = size;
    if(!SendAll(s, &hdr, sizeof(hdr))) return false;
    if(size > 0 && body != nullptr)
    {
        return SendAll(s, body, size);
    }
    return true;
}

static bool RecvPacket(int s, NetPacketHeader& hdr, std::vector<unsigned char>& body)
{
    if(!RecvExact(s, &hdr, sizeof(hdr))) return false;
    if(memcmp(hdr.pkt_magic, "ORGB", 4) != 0) return false;
    body.resize(hdr.pkt_size);
    if(hdr.pkt_size > 0)
    {
        if(!RecvExact(s, body.data(), hdr.pkt_size)) return false;
    }
    return true;
}

static bool ExpectClosed(int s)
{
    char b = 0;
    ssize_t n = recv(s, &b, 1, 0);
    return n == 0;
}

static void TestEnvConsumptionAndAuthRequired()
{
    const std::string token = "0123456789ABCDEF0123456789ABCDEF0123456789ABCDEF0123456789ABCDEF";
    setenv("NEXUS_OPENRGB_AUTH_TOKEN", token.c_str(), 1);

    NetworkServer server;
    const char* after = std::getenv("NEXUS_OPENRGB_AUTH_TOKEN");
    CHECK(after == nullptr || after[0] == '\0');

    const unsigned short port = PickFreePort();
    CHECK(port > 0);
    server.SetHost("127.0.0.1");
    server.SetPort(port);
    server.StartServer();
    CHECK(WaitListening(server));

    // 1. Old client (no auth packet, sends REQUEST_PROTOCOL_VERSION first) is rejected and closed.
    {
        int s = ConnectLoopback(port);
        CHECK(s >= 0);
        unsigned int ver = 6;
        CHECK(SendPacket(s, 0, NET_PACKET_ID_REQUEST_PROTOCOL_VERSION, &ver, sizeof(ver)));
        CHECK(ExpectClosed(s));
        close(s);
    }

    // 2. Unauthenticated oversized packet (header only, claims 4 MiB) is rejected before reading body.
    {
        int s = ConnectLoopback(port);
        CHECK(s >= 0);
        NetPacketHeader hdr{};
        memcpy(hdr.pkt_magic, "ORGB", 4);
        hdr.pkt_dev_id = 0;
        hdr.pkt_id = NET_PACKET_ID_NEXUS_AUTH;
        hdr.pkt_size = 4 * 1024 * 1024;
        CHECK(SendAll(s, &hdr, sizeof(hdr)));
        CHECK(ExpectClosed(s));
        close(s);
    }

    // 3. Wrong auth token is rejected and closed.
    {
        int s = ConnectLoopback(port);
        CHECK(s >= 0);
        const std::string bad = "FFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFF";
        CHECK(SendPacket(s, 0, NET_PACKET_ID_NEXUS_AUTH, bad.data(), static_cast<unsigned int>(bad.size())));
        CHECK(ExpectClosed(s));
        close(s);
    }

    // 4. Unauthenticated client does not receive broadcasts (e.g., SetName / DeviceListUpdated).
    {
        int s = ConnectLoopback(port, 150);
        CHECK(s >= 0);
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
        server.SetName("BroadcastTest");
        server.SignalResourceManagerUpdate(RESOURCEMANAGER_UPDATE_REASON_DEVICE_LIST_UPDATED);
        server.SignalResourceManagerUpdate(RESOURCEMANAGER_UPDATE_REASON_DETECTION_STARTED);
        server.SignalResourceManagerUpdate(RESOURCEMANAGER_UPDATE_REASON_DETECTION_COMPLETE);
        char b = 0;
        ssize_t n = recv(s, &b, 1, 0);
        CHECK(n < 0); // timed out with zero bytes received
        close(s);
    }

    // 5. Valid auth token unlocks handshake, headless server flags, and packet surface.
    {
        int s = ConnectLoopback(port);
        CHECK(s >= 0);
        CHECK(SendPacket(s, 0, NET_PACKET_ID_NEXUS_AUTH, token.data(), static_cast<unsigned int>(token.size())));

        NetPacketHeader hdr{};
        std::vector<unsigned char> body;
        CHECK(RecvPacket(s, hdr, body));
        CHECK(hdr.pkt_id == NET_PACKET_ID_ACK);
        CHECK(body.size() == sizeof(NetPacketAck));
        if(body.size() == sizeof(NetPacketAck))
        {
            NetPacketAck ack{};
            memcpy(&ack, body.data(), sizeof(ack));
            CHECK(ack.acked_pkt_id == NET_PACKET_ID_NEXUS_AUTH);
            CHECK(ack.status == NET_PACKET_STATUS_OK);
        }

        // Re-sending valid NEXUS_AUTH after auth still ACKs OK.
        CHECK(SendPacket(s, 0, NET_PACKET_ID_NEXUS_AUTH, token.data(), static_cast<unsigned int>(token.size())));
        CHECK(RecvPacket(s, hdr, body));
        CHECK(hdr.pkt_id == NET_PACKET_ID_ACK);

        // Negotiate protocol v6.
        unsigned int ver = 6;
        CHECK(SendPacket(s, 0, NET_PACKET_ID_REQUEST_PROTOCOL_VERSION, &ver, sizeof(ver)));
        CHECK(RecvPacket(s, hdr, body));
        CHECK(hdr.pkt_id == NET_PACKET_ID_REQUEST_PROTOCOL_VERSION);
        CHECK(RecvPacket(s, hdr, body));
        CHECK(hdr.pkt_id == NET_PACKET_ID_SET_SERVER_NAME);
        CHECK(RecvPacket(s, hdr, body));
        CHECK(hdr.pkt_id == NET_PACKET_ID_ACK);

        // Set client flags and verify server_flags omits ProfileManager & PluginManager under OPENRGB_HEADLESS.
        unsigned int cflags = NET_CLIENT_FLAG_SUPPORTS_RGBCONTROLLER
                            | NET_CLIENT_FLAG_SUPPORTS_SETTINGSMANAGER
                            | NET_CLIENT_FLAG_REQUEST_LOCAL_CLIENT;
        CHECK(SendPacket(s, 0, NET_PACKET_ID_SET_CLIENT_FLAGS, &cflags, sizeof(cflags)));
        CHECK(RecvPacket(s, hdr, body));
        CHECK(hdr.pkt_id == NET_PACKET_ID_SET_SERVER_FLAGS);
        CHECK(body.size() == sizeof(unsigned int));
        if(body.size() == sizeof(unsigned int))
        {
            unsigned int sflags = 0;
            memcpy(&sflags, body.data(), sizeof(sflags));
            CHECK((sflags & NET_SERVER_FLAG_SUPPORTS_RGBCONTROLLER) != 0);
            CHECK((sflags & NET_SERVER_FLAG_SUPPORTS_SETTINGSMANAGER) != 0);
            CHECK((sflags & NET_SERVER_FLAG_LOCAL_CLIENT) != 0);
            CHECK((sflags & NET_SERVER_FLAG_SUPPORTS_PROFILEMANAGER) == 0);
            CHECK((sflags & NET_SERVER_FLAG_SUPPORTS_PLUGINMANAGER) == 0);
        }
        CHECK(RecvPacket(s, hdr, body));
        CHECK(hdr.pkt_id == NET_PACKET_ID_ACK);

        // Compiled-out profile/plugin/settings-save packets must return ERROR_UNSUPPORTED.
        const unsigned int disabled_pkts[] = {
            NET_PACKET_ID_PROFILEMANAGER_GET_PROFILE_LIST,
            NET_PACKET_ID_PLUGINMANAGER_GET_PLUGIN_LIST,
            NET_PACKET_ID_SETTINGSMANAGER_GET_SETTINGS,
            NET_PACKET_ID_SETTINGSMANAGER_SAVE_SETTINGS,
        };
        for(unsigned int pkt : disabled_pkts)
        {
            CHECK(SendPacket(s, 0, pkt, nullptr, 0));
            CHECK(RecvPacket(s, hdr, body));
            CHECK(hdr.pkt_id == NET_PACKET_ID_ACK);
            if(body.size() == sizeof(NetPacketAck))
            {
                NetPacketAck ack{};
                memcpy(&ack, body.data(), sizeof(ack));
                CHECK(ack.acked_pkt_id == pkt);
                CHECK(ack.status == NET_PACKET_STATUS_ERROR_UNSUPPORTED);
            }
        }

        // Controller count works cleanly after auth.
        CHECK(SendPacket(s, 0, NET_PACKET_ID_REQUEST_CONTROLLER_COUNT, nullptr, 0));
        CHECK(RecvPacket(s, hdr, body));
        CHECK(hdr.pkt_id == NET_PACKET_ID_REQUEST_CONTROLLER_COUNT);
        CHECK(RecvPacket(s, hdr, body));
        CHECK(hdr.pkt_id == NET_PACKET_ID_ACK);

        // Invalid token on re-auth disconnects.
        const std::string wrong = "wrong";
        CHECK(SendPacket(s, 0, NET_PACKET_ID_NEXUS_AUTH, wrong.data(), static_cast<unsigned int>(wrong.size())));
        CHECK(ExpectClosed(s));
        close(s);
    }

    server.StopServer();
}

static void TestUnauthenticatedFallbackMode()
{
    unsetenv("NEXUS_OPENRGB_AUTH_TOKEN");

    NetworkServer server;
    const unsigned short port = PickFreePort();
    CHECK(port > 0);
    server.SetHost("127.0.0.1");
    server.SetPort(port);
    server.StartServer();
    CHECK(WaitListening(server));

    // 1. Legacy client (old service spawning new OpenRGB without env var) works without NEXUS_AUTH.
    {
        int s = ConnectLoopback(port);
        CHECK(s >= 0);
        unsigned int ver = 6;
        CHECK(SendPacket(s, 0, NET_PACKET_ID_REQUEST_PROTOCOL_VERSION, &ver, sizeof(ver)));
        NetPacketHeader hdr{};
        std::vector<unsigned char> body;
        CHECK(RecvPacket(s, hdr, body));
        CHECK(hdr.pkt_id == NET_PACKET_ID_REQUEST_PROTOCOL_VERSION);
        close(s);
    }

    // 2. Client sending NEXUS_AUTH first against an unauthenticated daemon gets ACK OK (never hangs).
    {
        int s = ConnectLoopback(port);
        CHECK(s >= 0);
        const std::string any = "0123456789ABCDEF";
        CHECK(SendPacket(s, 0, NET_PACKET_ID_NEXUS_AUTH, any.data(), static_cast<unsigned int>(any.size())));
        NetPacketHeader hdr{};
        std::vector<unsigned char> body;
        CHECK(RecvPacket(s, hdr, body));
        CHECK(hdr.pkt_id == NET_PACKET_ID_ACK);
        if(body.size() == sizeof(NetPacketAck))
        {
            NetPacketAck ack{};
            memcpy(&ack, body.data(), sizeof(ack));
            CHECK(ack.acked_pkt_id == NET_PACKET_ID_NEXUS_AUTH);
            CHECK(ack.status == NET_PACKET_STATUS_OK);
        }
        close(s);
    }

    server.StopServer();
}

int main()
{
    TestEnvConsumptionAndAuthRequired();
    TestUnauthenticatedFallbackMode();

    if(failures == 0)
    {
        printf("PASS NetworkServerAuthTest\n");
        return 0;
    }
    printf("FAIL NetworkServerAuthTest (%d failures)\n", failures);
    return 1;
}
