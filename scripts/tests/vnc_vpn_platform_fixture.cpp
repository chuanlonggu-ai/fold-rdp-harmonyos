// Only the platform network inventory and socket binding are substituted.
// The production TCP connector, route matcher and RFB engine use real sockets.
#include <network/netmanager/net_connection.h>
#include <cstring>
#include <string>
#include <sys/socket.h>

namespace {
std::string mode;
bool bound = false;
}
void setVpnFixture(const char* value) {
    mode = value;
    bound = false;
}
int32_t OH_NetConn_GetDefaultNet(NetConn_NetHandle* net) {
    if (mode != "default-vpn") return -1;
    net->netId = 107;
    return 0;
}
int32_t OH_NetConn_GetAllNets(NetConn_NetHandleList* nets) {
    if (mode == "inventory-error") return -1;
    nets->netHandleListSize = (mode == "offline" || mode == "default-vpn") ? 0 : 1;
    nets->netHandles[0].netId = 107;
    return 0;
}
int32_t OH_NetConn_GetNetCapabilities(NetConn_NetHandle* net, NetConn_NetCapabilities* caps) {
    if (mode == "capabilities-error" || net->netId != 107) return -1;
    caps->bearerTypesSize = 1;
    caps->bearerTypes[0] = mode == "wifi" ? NETCONN_BEARER_WIFI : NETCONN_BEARER_VPN;
    return 0;
}
int32_t OH_NetConn_GetConnectionProperties(NetConn_NetHandle*, NetConn_ConnectionProperties* props) {
    if (mode == "properties-error") return -1;
    std::strcpy(props->ifaceName, "fixture");
    props->netAddrListSize = 1;
    std::strcpy(props->netAddrList[0].address, mode == "wrong-source" ? "127.0.0.2" : "127.0.0.1");
    props->routeListSize = 1;
    auto& route = props->routeList[0];
    if (mode == "withdrawn" && bound) props->routeListSize = 0;
    if (mode == "other-interface") std::strcpy(route.iface, "other");
    route.destination.prefixlen = mode == "exit" ? 0 : 32;
    std::strcpy(route.destination.address, mode == "unrouted" ? "127.0.0.2" : "127.0.0.1");
    return 0;
}
int32_t OH_NetConn_BindSocket(int32_t fd, NetConn_NetHandle* net) {
    sockaddr_storage peer{};
    socklen_t size = sizeof(peer);
    if (net->netId != 107 || getpeername(fd, reinterpret_cast<sockaddr*>(&peer), &size) == 0) return -1;
    bound = true;
    return mode == "denied" ? -1 : 0;
}

int32_t OH_NetConn_GetAddrInfo(char* host, char* port, addrinfo* hints, addrinfo** result, int32_t netId) {
    if (netId != 107 || std::string(host) != "mac.fixture.invalid") return EAI_NONAME;
    return getaddrinfo("127.0.0.1", port, hints, result);
}
int32_t OH_NetConn_FreeDnsResult(addrinfo* result) {
    freeaddrinfo(result);
    return 0;
}
