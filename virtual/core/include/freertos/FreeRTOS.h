// FreeRTOS on the virtual board: the subset the SDK and common sketches use, on pthreads, with Arduino-ESP32's
// 1 kHz tick, so pdMS_TO_TICKS means what it means on the board. Anything else is a compile error.
#ifndef INC_FREERTOS_H
#define INC_FREERTOS_H

#include <stddef.h>
#include <stdint.h>

#include <sdkconfig.h>

typedef int BaseType_t;
typedef unsigned int UBaseType_t;
typedef uint32_t TickType_t;
typedef uint32_t StackType_t;

#define pdFALSE ((BaseType_t)0)
#define pdTRUE ((BaseType_t)1)
#define pdPASS (pdTRUE)
#define pdFAIL (pdFALSE)
#define errQUEUE_EMPTY ((BaseType_t)0)
#define errQUEUE_FULL ((BaseType_t)0)
#define errCOULD_NOT_ALLOCATE_REQUIRED_MEMORY (-1)

#define configTICK_RATE_HZ CONFIG_FREERTOS_HZ
#define portTICK_PERIOD_MS ((TickType_t)1000 / configTICK_RATE_HZ)
#define portTICK_RATE_MS portTICK_PERIOD_MS
#define portMAX_DELAY ((TickType_t)0xffffffffUL)
#define pdMS_TO_TICKS(xTimeInMs) ((TickType_t)(((TickType_t)(xTimeInMs) * (TickType_t)configTICK_RATE_HZ) / (TickType_t)1000U))
#define pdTICKS_TO_MS(xTicks) ((TickType_t)((uint64_t)(xTicks)*1000U / configTICK_RATE_HZ))
#define configMAX_PRIORITIES 25
#define configMINIMAL_STACK_SIZE 768
#define tskIDLE_PRIORITY ((UBaseType_t)0U)
#define tskNO_AFFINITY ((BaseType_t)0x7FFFFFFF)
#define portNUM_PROCESSORS SOC_CPU_CORES_NUM
#define configNUMBER_OF_CORES SOC_CPU_CORES_NUM
#define xPortGetCoreID() 0

// Critical sections: one lock per portMUX_TYPE, recursive as on the board's spinlocks per core.
typedef struct
{
    void *lock;
} portMUX_TYPE;
#define portMUX_INITIALIZER_UNLOCKED {nullptr}
#ifdef __cplusplus
extern "C" {
#endif
void vPortEnterCritical(portMUX_TYPE *mux);
void vPortExitCritical(portMUX_TYPE *mux);
void vPortCPUInitializeMutex(portMUX_TYPE *mux);
#ifdef __cplusplus
}
#endif
#define portENTER_CRITICAL(mux) vPortEnterCritical(mux)
#define portEXIT_CRITICAL(mux) vPortExitCritical(mux)
#define portENTER_CRITICAL_ISR(mux) vPortEnterCritical(mux)
#define portEXIT_CRITICAL_ISR(mux) vPortExitCritical(mux)
#define portENTER_CRITICAL_SAFE(mux) vPortEnterCritical(mux)
#define portEXIT_CRITICAL_SAFE(mux) vPortExitCritical(mux)
#define taskENTER_CRITICAL(mux) vPortEnterCritical(mux)
#define taskEXIT_CRITICAL(mux) vPortExitCritical(mux)
#define portYIELD_FROM_ISR(...) ((void)0)
#define portYIELD() vTaskDelay(0)
#define taskYIELD() vTaskDelay(0)

#endif
