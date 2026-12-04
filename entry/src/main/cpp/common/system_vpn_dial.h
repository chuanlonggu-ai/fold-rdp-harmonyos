#pragma once

#include <cstdint>
#include <functional>
#include <string>

namespace remotedesk::net {
int DialSystemVpn(const char* host, uint16_t port, uint32_t timeoutMs,
                  const std::function<bool()>& cancelled, std::string* failure);
}
