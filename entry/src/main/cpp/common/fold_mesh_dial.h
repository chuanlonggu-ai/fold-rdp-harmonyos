#pragma once

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Worker threads only. The caller owns the blocking connected stream fd. */
int fold_mesh_dial(const char* host, uint16_t port, uint32_t timeout_ms);
// Provider-independent route used by desktop protocols that need a protected stream.
int fold_system_vpn_dial(const char* host, uint16_t port, uint32_t timeout_ms);

#ifdef __cplusplus
}

#include <functional>
#include <string>

namespace FoldMesh {
using Publisher = std::function<bool(const std::string&, const std::string&, uint16_t, uint32_t)>;
void SetPublisher(Publisher publish);
void Complete(const std::string& id, uint16_t port, const std::string& client, const std::string& server,
              const std::string& reason = {});
int Dial(const char* host, uint16_t port, uint32_t timeoutMs, const std::function<bool()>& cancelled,
         std::string* failure = nullptr);
int DialVnc(const char* host, uint16_t port, uint32_t timeoutMs, const std::function<bool()>& cancelled,
            bool systemVpn, std::string* failure);
std::string ProbeVncBanner(const char* host, uint16_t port, uint32_t timeoutMs, bool systemVpn = true);
}
#endif
