#include "system_vpn_dial.h"

#if defined(__OHOS__) || defined(FOLD_VPN_PLATFORM_FIXTURE)
#include "happy_eyeballs_connector.h"
#include <network/netmanager/net_connection.h>
#include <algorithm>
#include <arpa/inet.h>
#include <array>
#include <cstring>
#include <iterator>
#include <memory>
#include <unistd.h>
#include <vector>

namespace {
using namespace remotedesk::net;

enum class Bearer { unavailable, other, vpn };

Bearer bearer(NetConn_NetHandle net) {
    NetConn_NetCapabilities caps{};
    if (OH_NetConn_GetNetCapabilities(&net, &caps) != 0 || caps.bearerTypesSize < 1 ||
        static_cast<size_t>(caps.bearerTypesSize) > std::size(caps.bearerTypes)) return Bearer::unavailable;
    const auto end = caps.bearerTypes + caps.bearerTypesSize;
    return std::find(caps.bearerTypes, end, NETCONN_BEARER_VPN) != end ? Bearer::vpn : Bearer::other;
}

const char* routeFailure(NetConn_NetHandle net, const sockaddr_storage& address, const sockaddr_storage* local = nullptr) {
    if (bearer(net) != Bearer::vpn) return "E-VNC-VPN-BEARER";
    const auto props = std::make_unique<NetConn_ConnectionProperties>();
    if (OH_NetConn_GetConnectionProperties(&net, props.get()) != 0 || !props->ifaceName[0] ||
        props->routeListSize < 1 || static_cast<size_t>(props->routeListSize) > std::size(props->routeList)) return "E-VNC-VPN-PROPERTIES";
    const int family = address.ss_family;
    if (family != AF_INET && family != AF_INET6) return "E-VNC-VPN-ROUTE";
    const auto bytes = family == AF_INET
        ? reinterpret_cast<const unsigned char*>(&reinterpret_cast<const sockaddr_in&>(address).sin_addr)
        : reinterpret_cast<const unsigned char*>(&reinterpret_cast<const sockaddr_in6&>(address).sin6_addr);
    if (local) {
        if (local->ss_family != family || props->netAddrListSize < 1 ||
            static_cast<size_t>(props->netAddrListSize) > std::size(props->netAddrList)) return "E-VNC-VPN-SOURCE";
        const void* source = family == AF_INET
            ? static_cast<const void*>(&reinterpret_cast<const sockaddr_in*>(local)->sin_addr)
            : static_cast<const void*>(&reinterpret_cast<const sockaddr_in6*>(local)->sin6_addr);
        const auto ownsSource = [&](const auto& addressInfo) {
            std::array<unsigned char, 16> vpnAddress{};
            return inet_pton(family, addressInfo.address, vpnAddress.data()) == 1 &&
                   std::memcmp(source, vpnAddress.data(), family == AF_INET ? 4 : 16) == 0;
        };
        if (!std::any_of(props->netAddrList, props->netAddrList + props->netAddrListSize, ownsSource)) return "E-VNC-VPN-SOURCE";
    }
    const char* failure = "E-VNC-VPN-ROUTE";
    for (int i = 0; i < props->routeListSize; ++i) {
        const auto& route = props->routeList[i];
        const int bits = route.destination.prefixlen;
        // A default internet exit alone does not identify a route to a mesh peer.
        if (bits <= 0 || route.isDefaultRoute || bits > (family == AF_INET ? 32 : 128)) continue;
        std::array<unsigned char, 16> network{};
        if (inet_pton(family, route.destination.address, network.data()) != 1) continue;
        const int whole = bits / 8, tail = bits % 8;
        if (std::memcmp(network.data(), bytes, whole) == 0 &&
            (!tail || ((network[whole] ^ bytes[whole]) >> (8 - tail)) == 0)) {
            if (!route.iface[0] || std::strncmp(route.iface, props->ifaceName, sizeof(route.iface)) == 0) return nullptr;
            failure = "E-VNC-VPN-INTERFACE";
        }
    }
    return failure;
}
}
#endif

namespace remotedesk::net {
int DialSystemVpn(const char* host, uint16_t port, uint32_t timeoutMs,
                  const std::function<bool()>& cancelled, std::string* failure) {
    if (failure) *failure = "E-VNC-VPN-ROUTE";
#if defined(__OHOS__) || defined(FOLD_VPN_PLATFORM_FIXTURE)
    if (!host || !*host || !port || !timeoutMs || (cancelled && cancelled())) return -1;
    NetConn_NetHandleList nets{};
    const bool inventoryOk = OH_NetConn_GetAllNets(&nets) == 0 && nets.netHandleListSize >= 0 &&
        static_cast<size_t>(nets.netHandleListSize) <= std::size(nets.netHandles);
    // The active default and the list are independent platform snapshots. Give
    // the system-selected handle priority and verify its bearer just like the rest.
    std::vector<NetConn_NetHandle> candidates;
    NetConn_NetHandle current{};
    if (OH_NetConn_GetDefaultNet(&current) == 0 && current.netId > 0 && bearer(current) == Bearer::vpn) {
        candidates.push_back(current);
    }
    if (inventoryOk) {
        for (int i = 0; i < nets.netHandleListSize; ++i) {
            if (candidates.empty() || nets.netHandles[i].netId != candidates.front().netId) {
                candidates.push_back(nets.netHandles[i]);
            }
        }
    } else if (candidates.empty()) {
        if (failure) *failure = "E-VNC-VPN-INVENTORY";
        return -1;
    }
    if (failure) *failure = "E-VNC-VPN-NOT-VISIBLE";
    bool sawVpn = false;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeoutMs);
    for (auto net : candidates) {
        if (net.netId <= 0) continue;
        const auto kind = bearer(net);
        if (kind != Bearer::vpn) {
            if (!sawVpn && kind == Bearer::unavailable && failure) *failure = "E-VNC-VPN-BEARER";
            continue;
        }
        sawVpn = true;
        auto resolved = ResolveTcpAddresses(host, std::to_string(port), deadline, cancelled, AF_UNSPEC, 16, net.netId);
        if (resolved.status != ResolveStatus::Ready) {
            if (failure) *failure = "E-VNC-VPN-DNS";
            continue;
        }
        ConnectOptions options;
        options.deadline = deadline;
        options.cancelled = cancelled;
        bool socketBound = false;
        options.prepareSocket = [&](int fd, const ResolvedAddress& address) {
            const char* reason = routeFailure(net, address.storage);
            if (!reason && OH_NetConn_BindSocket(fd, &net) != 0) reason = "E-VNC-VPN-BIND";
            if (reason) {
                if (failure && !socketBound) *failure = reason;
                return false;
            }
            socketBound = true;
            if (failure) *failure = "E-VNC-VPN-CONNECT";
            return true;
        };
        const auto connected = ConnectTcpCandidates(resolved.addresses, options);
        if (connected.descriptor < 0) continue;
        sockaddr_storage peer{}, local{};
        socklen_t size = sizeof(peer), localSize = sizeof(local);
        const char* finalFailure = "E-VNC-VPN-RECHECK";
        if (getpeername(connected.descriptor, reinterpret_cast<sockaddr*>(&peer), &size) == 0 &&
            getsockname(connected.descriptor, reinterpret_cast<sockaddr*>(&local), &localSize) == 0) {
            const char* reason = routeFailure(net, peer, &local);
            if (!reason && !(cancelled && cancelled())) {
                if (failure) failure->clear();
                return connected.descriptor;
            }
            if (reason && std::strcmp(reason, "E-VNC-VPN-SOURCE") == 0) finalFailure = reason;
        }
        close(connected.descriptor);
        if (failure) *failure = finalFailure;
        return -1;
    }
#endif
    return -1;
}
}
