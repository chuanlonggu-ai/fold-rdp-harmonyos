#include "rustdesk/pro_mesh_http.h"
#include <napi/native_api.h>

#include <memory>
#include <new>

namespace {
struct Work {
    napi_async_work work = nullptr;
    napi_deferred deferred = nullptr;
    std::string baseUrl, path, method, token, body;
    RustDeskProMesh::Response response;
};

bool getText(napi_env env, napi_value arg, size_t limit, std::string& output) {
    size_t length = 0;
    if (napi_get_value_string_utf8(env, arg, nullptr, 0, &length) != napi_ok || length > limit) return false;
    std::string text(length + 1, '\0');
    size_t copied = 0;
    if (napi_get_value_string_utf8(env, arg, text.data(), text.size(), &copied) != napi_ok || copied != length) return false;
    text.resize(length);
    output.swap(text);
    return true;
}

void execute(napi_env, void* data) {
    auto* job = static_cast<Work*>(data);
    job->response = RustDeskProMesh::Request(job->baseUrl, job->path, job->method, job->token, job->body);
}

void reject(napi_env env, napi_deferred deferred) {
    napi_value message, error;
    if (napi_create_string_utf8(env, "mesh_request_failed", NAPI_AUTO_LENGTH, &message) == napi_ok &&
        napi_create_error(env, nullptr, message, &error) == napi_ok) napi_reject_deferred(env, deferred, error);
}

void complete(napi_env env, napi_status state, void* data) {
    std::unique_ptr<Work> job(static_cast<Work*>(data));
    napi_value result, status, body;
    if (state == napi_ok && job->response.status > 0 && napi_create_object(env, &result) == napi_ok &&
        napi_create_int32(env, job->response.status, &status) == napi_ok &&
        napi_create_string_utf8(env, job->response.body.data(), job->response.body.size(), &body) == napi_ok &&
        napi_set_named_property(env, result, "status", status) == napi_ok &&
        napi_set_named_property(env, result, "body", body) == napi_ok) {
        napi_resolve_deferred(env, job->deferred, result);
    } else { reject(env, job->deferred); }
    napi_delete_async_work(env, job->work);
}

napi_value request(napi_env env, napi_callback_info info) {
    size_t count = 5;
    napi_value args[5], promise, name;
    auto job = std::make_unique<Work>();
    if (napi_get_cb_info(env, info, &count, args, nullptr, nullptr) != napi_ok || count != 5 ||
        !getText(env, args[0], 4096, job->baseUrl) || !getText(env, args[1], 8192, job->path) ||
        !getText(env, args[2], 4, job->method) || !getText(env, args[3], 16384, job->token) ||
        !getText(env, args[4], 65536, job->body)) {
        napi_throw_type_error(env, nullptr, "invalid_mesh_request");
        return nullptr;
    }
    if (napi_create_promise(env, &job->deferred, &promise) != napi_ok) return nullptr;
    if (napi_create_string_utf8(env, "rustDeskProMeshRequest", NAPI_AUTO_LENGTH, &name) != napi_ok ||
        napi_create_async_work(env, nullptr, name, execute, complete, job.get(), &job->work) != napi_ok ||
        napi_queue_async_work(env, job->work) != napi_ok) {
        if (job->work != nullptr) napi_delete_async_work(env, job->work);
        reject(env, job->deferred);
        return promise;
    }
    job.release();
    return promise;
}
}

namespace RustDeskProMeshNapi {
bool Init(napi_env env, napi_value exports) {
    napi_value fn;
    return napi_create_function(env, "rustDeskProMeshRequest", NAPI_AUTO_LENGTH, request, nullptr, &fn) == napi_ok &&
        napi_set_named_property(env, exports, "rustDeskProMeshRequest", fn) == napi_ok;
}
}
