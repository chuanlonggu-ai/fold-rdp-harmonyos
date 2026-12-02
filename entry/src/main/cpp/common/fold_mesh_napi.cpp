#include "fold_mesh_dial.h"
#include <napi/native_api.h>
#include <memory>
#include <mutex>
#include <openssl/crypto.h>
#include <thread>

namespace FoldMeshNapi {
namespace {
struct Dispatch {
    std::string id, host;
    uint16_t port;
    uint32_t timeout;
};
struct Bridge {
    std::mutex mutex;
    napi_threadsafe_function callback = nullptr;
    std::thread::id jsThread;
};
std::mutex ownerMutex;
napi_env owner = nullptr;
std::shared_ptr<Bridge> active;

napi_value string(napi_env env, const std::string& value) {
    napi_value result = nullptr;
    napi_create_string_utf8(env, value.data(), value.size(), &result);
    return result;
}
bool getString(napi_env env, napi_value value, std::string& result) {
    char bytes[65]{};
    size_t n = 0;
    if (napi_get_value_string_utf8(env, value, nullptr, 0, &n) != napi_ok || n > 64 ||
        napi_get_value_string_utf8(env, value, bytes, sizeof(bytes), &n) != napi_ok) return false;
    result.assign(bytes, n);
    OPENSSL_cleanse(bytes, sizeof(bytes));
    return true;
}
void deliver(napi_env env, napi_value callback, void*, void* pointer) {
    std::unique_ptr<Dispatch> data(static_cast<Dispatch*>(pointer));
    if (!env || !callback || !data) return;
    napi_value receiver = nullptr;
    napi_get_undefined(env, &receiver);
    napi_value args[]{string(env, data->id), string(env, data->host), nullptr, nullptr};
    napi_create_uint32(env, data->port, &args[2]);
    napi_create_uint32(env, data->timeout, &args[3]);
    if (napi_call_function(env, receiver, callback, 4, args, nullptr) != napi_ok)
        FoldMesh::Complete(data->id, 0, "", "");
}
void cleanup(void* pointer) {
    std::lock_guard<std::mutex> ownerLock(ownerMutex);
    if (!active || owner != static_cast<napi_env>(pointer)) return;
    FoldMesh::SetPublisher({});
    {
        std::lock_guard<std::mutex> lock(active->mutex);
        if (active->callback) napi_release_threadsafe_function(active->callback, napi_tsfn_abort);
        active->callback = nullptr;
    }
    active.reset();
    owner = nullptr;
}
napi_value install(napi_env env, napi_callback_info info) {
    size_t argc = 1;
    napi_value callback = nullptr;
    napi_valuetype type;
    napi_value result = nullptr;
    napi_get_boolean(env, false, &result);
    if (napi_get_cb_info(env, info, &argc, &callback, nullptr, nullptr) != napi_ok || argc != 1 ||
        napi_typeof(env, callback, &type) != napi_ok || type != napi_function) return result;
    std::lock_guard<std::mutex> ownerLock(ownerMutex);
    if (owner) {
        napi_get_boolean(env, owner == env, &result);
        return result;
    }
    auto bridge = std::make_shared<Bridge>();
    bridge->jsThread = std::this_thread::get_id();
    if (napi_create_threadsafe_function(env, callback, nullptr, string(env, "FoldMeshDial"),
            32, 1, nullptr, nullptr, nullptr, deliver, &bridge->callback) != napi_ok) return result;
    if (napi_add_env_cleanup_hook(env, cleanup, env) != napi_ok) {
        napi_release_threadsafe_function(bridge->callback, napi_tsfn_abort);
        return result;
    }
    napi_unref_threadsafe_function(env, bridge->callback);
    owner = env;
    active = bridge;
    FoldMesh::SetPublisher([bridge](const std::string& id, const std::string& host, uint16_t port, uint32_t timeout) {
        if (std::this_thread::get_id() == bridge->jsThread) return false;
        auto dispatch = std::make_unique<Dispatch>(Dispatch{id, host, port, timeout});
        std::lock_guard<std::mutex> lock(bridge->mutex);
        if (!bridge->callback || napi_call_threadsafe_function(bridge->callback, dispatch.get(), napi_tsfn_nonblocking) != napi_ok)
            return false;
        dispatch.release();
        return true;
    });
    napi_get_boolean(env, true, &result);
    return result;
}
napi_value complete(napi_env env, napi_callback_info info) {
    napi_value args[4]{};
    size_t argc = 4;
    uint32_t port = 0;
    std::string id, client, server;
    std::lock_guard<std::mutex> ownerLock(ownerMutex);
    if (env == owner && napi_get_cb_info(env, info, &argc, args, nullptr, nullptr) == napi_ok && argc == 4 &&
        getString(env, args[0], id) && id.size() == 64 && napi_get_value_uint32(env, args[1], &port) == napi_ok &&
        port <= 65535 && getString(env, args[2], client) && getString(env, args[3], server))
        FoldMesh::Complete(id, static_cast<uint16_t>(port), client, server);
    if (!client.empty()) OPENSSL_cleanse(&client[0], client.size());
    if (!server.empty()) OPENSSL_cleanse(&server[0], server.size());
    return nullptr;
}
}
void Init(napi_env env, napi_value exports) {
    napi_property_descriptor properties[]{
        {"installMeshDialPublisher", nullptr, install, nullptr, nullptr, nullptr, napi_default, nullptr},
        {"completeMeshDial", nullptr, complete, nullptr, nullptr, nullptr, napi_default, nullptr}
    };
    napi_define_properties(env, exports, 2, properties);
}
}
