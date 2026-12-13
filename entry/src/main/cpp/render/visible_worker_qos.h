#pragma once

#if defined(__OHOS__)
#include <qos/qos.h>
#endif

// Dedicated receive and display workers handle user-visible remote frames.
// Thread priority is best effort and ends with the worker, including on failure.
class VisibleWorkerQosScope final {
  public:
    VisibleWorkerQosScope() noexcept {
#if defined(__OHOS__)
        applied_ = OH_QoS_SetThreadQoS(QOS_USER_INITIATED) == 0;
#endif
    }

    ~VisibleWorkerQosScope() {
#if defined(__OHOS__)
        if (applied_) {
            (void)OH_QoS_ResetThreadQoS();
        }
#endif
    }

    VisibleWorkerQosScope(const VisibleWorkerQosScope&) = delete;
    VisibleWorkerQosScope& operator=(const VisibleWorkerQosScope&) = delete;

  private:
#if defined(__OHOS__)
    bool applied_ = false;
#endif
};
