#pragma once

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

void ABinderProcess_setThreadPoolMaxThreadCount(uint32_t numThreads);
void ABinderProcess_startThreadPool(void);
void ABinderProcess_joinThreadPool(void);

#ifdef __cplusplus
}
#endif
