// FreeRTOS on the virtual board: tasks are threads, queues and semaphores are mutex-and-condition objects.
// A task that deletes itself ends its thread at once. A task deleted by another one ends at its next delay,
// notification wait, or queue or semaphore call (a thread can't be stopped from outside safely); one blocked
// for ever without such a call keeps running.
#include <freertos/FreeRTOS.h>
#include <freertos/queue.h>
#include <freertos/semphr.h>
#include <freertos/task.h>

#include <Arduino.h>
#include <NivaloVirtualBoard.h>

#include <pthread.h>
#include <time.h>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <mutex>
#include <new>
#include <string>
#include <thread>
#include <vector>

struct NivaloVirtualTask
{
    std::string name;
    uint32_t stackDepth = 0U;
    UBaseType_t priority = 0U;
    std::mutex notifyLock;
    std::condition_variable notifyChanged;
    uint32_t notifyValue = 0U;
    bool notifyPending = false;
    // Set by vTaskDelete from another task; the task ends at its next delay or wait. A deleted task's
    // record is kept (a handle another task still holds stays harmless), its thread isn't.
    std::atomic<bool> deleteRequested{false};
};

namespace
{
std::mutex tasksLock;
std::vector<NivaloVirtualTask *> &tasks()
{
    static std::vector<NivaloVirtualTask *> all;
    return all;
}
thread_local NivaloVirtualTask *currentTask = nullptr;

// The task of a thread FreeRTOS didn't create (main(), which runs setup() and loop(), and esp_timer's).
NivaloVirtualTask *adoptCurrentThread()
{
    if (currentTask != nullptr) return currentTask;
    NivaloVirtualTask *task = new NivaloVirtualTask();
    task->name = "loopTask";
    task->stackDepth = CONFIG_ARDUINO_LOOP_STACK_SIZE;
    task->priority = 1U;
    currentTask = task;
    std::lock_guard<std::mutex> guard(tasksLock);
    tasks().push_back(task);
    return task;
}

// Ends the calling task's thread, as FreeRTOS ends a deleted task: it leaves the registry and never runs again.
[[noreturn]] void endCurrentTask()
{
    NivaloVirtualTask *task = currentTask;
    if (task != nullptr)
    {
        std::lock_guard<std::mutex> guard(tasksLock);
        std::vector<NivaloVirtualTask *> &all = tasks();
        for (size_t i = 0; i < all.size(); ++i)
        {
            if (all[i] == task)
            {
                all.erase(all.begin() + (long)i);
                break;
            }
        }
    }
    pthread_exit(nullptr);
}

// Ends the calling task here if another task deleted it.
void endIfDeleted()
{
    if (currentTask != nullptr && currentTask->deleteRequested.load(std::memory_order_acquire)) endCurrentTask();
}

std::chrono::steady_clock::time_point deadlineAfter(TickType_t ticks)
{
    return std::chrono::steady_clock::now() + std::chrono::milliseconds(pdTICKS_TO_MS(ticks));
}

// Waits on condition until ready() or the ticks pass; portMAX_DELAY waits for ever.
template <typename Ready>
bool waitFor(std::unique_lock<std::mutex> &lock, std::condition_variable &condition, TickType_t ticks, Ready ready)
{
    if (ticks == portMAX_DELAY)
    {
        condition.wait(lock, ready);
        return true;
    }
    return condition.wait_until(lock, deadlineAfter(ticks), ready);
}
} // namespace

extern "C" {
void vPortCPUInitializeMutex(portMUX_TYPE *mux)
{
    if (mux != nullptr && mux->lock == nullptr) mux->lock = new std::recursive_mutex();
}

void vPortEnterCritical(portMUX_TYPE *mux)
{
    // A portMUX_TYPE initialized with portMUX_INITIALIZER_UNLOCKED gets its lock on first use; one global
    // lock makes that first use safe.
    static std::mutex creation;
    {
        std::lock_guard<std::mutex> guard(creation);
        vPortCPUInitializeMutex(mux);
    }
    static_cast<std::recursive_mutex *>(mux->lock)->lock();
}

void vPortExitCritical(portMUX_TYPE *mux) { static_cast<std::recursive_mutex *>(mux->lock)->unlock(); }
} // extern "C"

namespace
{
struct TaskStart
{
    NivaloVirtualTask *task;
    TaskFunction_t code;
    void *parameters;
};

void *runTask(void *argument)
{
    const TaskStart start = *static_cast<TaskStart *>(argument);
    delete static_cast<TaskStart *>(argument);
    currentTask = start.task;
    start.code(start.parameters);
    // A FreeRTOS task never returns; the board would stop here.
    nivaloVirtualRestart("a task returned from its function");
}
} // namespace

extern "C" {
BaseType_t xTaskCreatePinnedToCore(TaskFunction_t code, const char *name, uint32_t stackDepth, void *parameters,
                                   UBaseType_t priority, TaskHandle_t *createdTask, BaseType_t)
{
    NivaloVirtualTask *task = new (std::nothrow) NivaloVirtualTask();
    TaskStart *start = new (std::nothrow) TaskStart();
    if (task == nullptr || start == nullptr || code == nullptr)
    {
        delete task;
        delete start;
        return errCOULD_NOT_ALLOCATE_REQUIRED_MEMORY;
    }
    task->name = name != nullptr ? name : "";
    task->stackDepth = stackDepth;
    task->priority = priority;
    start->task = task;
    start->code = code;
    start->parameters = parameters;
    // The host's code needs more stack than the board's (64-bit pointers, no stack-saving build options):
    // at least 256 KiB, more for a task that asks for more than 64 KiB.
    pthread_attr_t attributes;
    pthread_attr_init(&attributes);
    const size_t asked = (size_t)stackDepth * 4U;
    (void)pthread_attr_setstacksize(&attributes, asked > 256U * 1024U ? asked : 256U * 1024U);
    (void)pthread_attr_setdetachstate(&attributes, PTHREAD_CREATE_DETACHED);
    {
        // Registered before it runs, so it can find itself; a creation that fails leaves no trace.
        std::lock_guard<std::mutex> guard(tasksLock);
        tasks().push_back(task);
    }
    pthread_t thread;
    const int created = pthread_create(&thread, &attributes, runTask, start);
    pthread_attr_destroy(&attributes);
    if (created != 0)
    {
        {
            std::lock_guard<std::mutex> guard(tasksLock);
            tasks().pop_back();
        }
        delete start;
        delete task;
        return errCOULD_NOT_ALLOCATE_REQUIRED_MEMORY;
    }
    if (createdTask != nullptr) *createdTask = task;
    return pdPASS;
}

BaseType_t xTaskCreate(TaskFunction_t code, const char *name, uint32_t stackDepth, void *parameters,
                       UBaseType_t priority, TaskHandle_t *createdTask)
{
    return xTaskCreatePinnedToCore(code, name, stackDepth, parameters, priority, createdTask, tskNO_AFFINITY);
}

void vTaskDelete(TaskHandle_t task)
{
    if (task == nullptr || task == adoptCurrentThread()) endCurrentTask();
    {
        std::lock_guard<std::mutex> guard(tasksLock);
        bool known = false;
        for (NivaloVirtualTask *each : tasks()) known = known || each == task;
        if (!known) return;
    }
    std::lock_guard<std::mutex> guard(task->notifyLock);
    task->deleteRequested.store(true, std::memory_order_release);
    task->notifyChanged.notify_all();
}

void vTaskDelay(TickType_t ticks)
{
    NivaloVirtualTask *task = adoptCurrentThread();
    endIfDeleted();
    if (ticks == 0U)
    {
        std::this_thread::yield();
        return;
    }
    // Sleeps on the task's own condition, so vTaskDelete from another task ends it at once.
    {
        std::unique_lock<std::mutex> lock(task->notifyLock);
        (void)task->notifyChanged.wait_until(lock, deadlineAfter(ticks), [task]() {
            return task->deleteRequested.load(std::memory_order_acquire);
        });
    }
    endIfDeleted();
}

void vTaskDelayUntil(TickType_t *previousWakeTime, TickType_t timeIncrement)
{
    const TickType_t wake = *previousWakeTime + timeIncrement;
    const TickType_t now = xTaskGetTickCount();
    if ((int32_t)(wake - now) > 0) vTaskDelay(wake - now);
    *previousWakeTime = wake;
}

TickType_t xTaskGetTickCount(void) { return (TickType_t)(nivaloVirtualMicros() / 1000ULL); }
TickType_t xTaskGetTickCountFromISR(void) { return xTaskGetTickCount(); }
TaskHandle_t xTaskGetCurrentTaskHandle(void) { return adoptCurrentThread(); }

TaskHandle_t xTaskGetHandle(const char *name)
{
    std::lock_guard<std::mutex> guard(tasksLock);
    for (NivaloVirtualTask *task : tasks())
    {
        if (name != nullptr && task->name == name) return task;
    }
    return nullptr;
}

char *pcTaskGetName(TaskHandle_t task)
{
    if (task == nullptr) task = adoptCurrentThread();
    return const_cast<char *>(task->name.c_str());
}

// Stacks aren't measured on the virtual board: a quarter of the task's stack, so the SDK's figure reads as
// plausible and nobody mistakes it for a measurement of a real board.
UBaseType_t uxTaskGetStackHighWaterMark(TaskHandle_t task)
{
    if (task == nullptr) task = adoptCurrentThread();
    return task->stackDepth / 4U;
}

UBaseType_t uxTaskPriorityGet(TaskHandle_t task) { return (task != nullptr ? task : adoptCurrentThread())->priority; }
void vTaskPrioritySet(TaskHandle_t task, UBaseType_t priority) { (task != nullptr ? task : adoptCurrentThread())->priority = priority; }
void vTaskSuspendAll(void) {}
BaseType_t xTaskResumeAll(void) { return pdFALSE; }

BaseType_t xTaskNotify(TaskHandle_t task, uint32_t value, eNotifyAction action)
{
    if (task == nullptr) return pdFAIL;
    std::lock_guard<std::mutex> guard(task->notifyLock);
    switch (action)
    {
    case eSetBits: task->notifyValue |= value; break;
    case eIncrement: ++task->notifyValue; break;
    case eSetValueWithOverwrite: task->notifyValue = value; break;
    case eSetValueWithoutOverwrite:
        if (task->notifyPending) return pdFAIL;
        task->notifyValue = value;
        break;
    case eNoAction: break;
    }
    task->notifyPending = true;
    task->notifyChanged.notify_all();
    return pdPASS;
}

BaseType_t xTaskNotifyFromISR(TaskHandle_t task, uint32_t value, eNotifyAction action, BaseType_t *woken)
{
    if (woken != nullptr) *woken = pdFALSE;
    return xTaskNotify(task, value, action);
}

BaseType_t xTaskNotifyGive(TaskHandle_t task) { return xTaskNotify(task, 0U, eIncrement); }
void vTaskNotifyGiveFromISR(TaskHandle_t task, BaseType_t *woken) { (void)xTaskNotifyFromISR(task, 0U, eIncrement, woken); }

uint32_t ulTaskNotifyTake(BaseType_t clearCountOnExit, TickType_t ticksToWait)
{
    NivaloVirtualTask *task = adoptCurrentThread();
    std::unique_lock<std::mutex> lock(task->notifyLock);
    (void)waitFor(lock, task->notifyChanged, ticksToWait, [task]() {
        return task->notifyValue != 0U || task->deleteRequested.load(std::memory_order_acquire);
    });
    if (task->deleteRequested.load(std::memory_order_acquire))
    {
        lock.unlock();
        endCurrentTask();
    }
    const uint32_t value = task->notifyValue;
    if (value != 0U) task->notifyValue = clearCountOnExit ? 0U : value - 1U;
    task->notifyPending = false;
    return value;
}

BaseType_t xTaskNotifyWait(uint32_t bitsToClearOnEntry, uint32_t bitsToClearOnExit, uint32_t *notificationValue,
                           TickType_t ticksToWait)
{
    NivaloVirtualTask *task = adoptCurrentThread();
    std::unique_lock<std::mutex> lock(task->notifyLock);
    if (!task->notifyPending) task->notifyValue &= ~bitsToClearOnEntry;
    const bool received = waitFor(lock, task->notifyChanged, ticksToWait, [task]() {
        return task->notifyPending || task->deleteRequested.load(std::memory_order_acquire);
    });
    if (task->deleteRequested.load(std::memory_order_acquire))
    {
        lock.unlock();
        endCurrentTask();
    }
    if (notificationValue != nullptr) *notificationValue = task->notifyValue;
    if (!received) return pdFALSE;
    task->notifyValue &= ~bitsToClearOnExit;
    task->notifyPending = false;
    return pdTRUE;
}

} // extern "C"

// --- Queues ----------------------------------------------------------------------------------------------

struct NivaloVirtualQueue
{
    std::mutex lock;
    std::condition_variable changed;
    std::deque<std::vector<uint8_t>> items;
    UBaseType_t length = 0U;
    UBaseType_t itemSize = 0U;
};

namespace
{
BaseType_t queueSend(QueueHandle_t queue, const void *item, TickType_t ticks, bool front, bool overwrite)
{
    endIfDeleted();
    if (queue == nullptr) return pdFAIL;
    std::unique_lock<std::mutex> lock(queue->lock);
    if (overwrite && queue->items.size() >= queue->length) queue->items.clear();
    const bool room = waitFor(lock, queue->changed, ticks, [queue]() { return queue->items.size() < queue->length; });
    if (!room)
    {
        lock.unlock();
        endIfDeleted();
        return errQUEUE_FULL;
    }
    std::vector<uint8_t> copy(queue->itemSize);
    if (queue->itemSize > 0U) memcpy(copy.data(), item, queue->itemSize);
    if (front) queue->items.push_front(std::move(copy));
    else queue->items.push_back(std::move(copy));
    queue->changed.notify_all();
    return pdPASS;
}

BaseType_t queueReceive(QueueHandle_t queue, void *buffer, TickType_t ticks, bool remove)
{
    endIfDeleted();
    if (queue == nullptr) return pdFAIL;
    std::unique_lock<std::mutex> lock(queue->lock);
    if (!waitFor(lock, queue->changed, ticks, [queue]() { return !queue->items.empty(); }))
    {
        lock.unlock();
        endIfDeleted();
        return errQUEUE_EMPTY;
    }
    if (queue->itemSize > 0U) memcpy(buffer, queue->items.front().data(), queue->itemSize);
    if (remove)
    {
        queue->items.pop_front();
        queue->changed.notify_all();
    }
    return pdPASS;
}
} // namespace

extern "C" {
QueueHandle_t xQueueCreate(UBaseType_t length, UBaseType_t itemSize)
{
    NivaloVirtualQueue *queue = new (std::nothrow) NivaloVirtualQueue();
    if (queue == nullptr || length == 0U) return nullptr;
    queue->length = length;
    queue->itemSize = itemSize;
    return queue;
}
void vQueueDelete(QueueHandle_t queue) { delete queue; }
BaseType_t xQueueSend(QueueHandle_t q, const void *item, TickType_t t) { return queueSend(q, item, t, false, false); }
BaseType_t xQueueSendToBack(QueueHandle_t q, const void *item, TickType_t t) { return queueSend(q, item, t, false, false); }
BaseType_t xQueueSendToFront(QueueHandle_t q, const void *item, TickType_t t) { return queueSend(q, item, t, true, false); }
BaseType_t xQueueOverwrite(QueueHandle_t q, const void *item) { return queueSend(q, item, 0U, false, true); }
BaseType_t xQueueSendFromISR(QueueHandle_t q, const void *item, BaseType_t *woken)
{
    if (woken != nullptr) *woken = pdFALSE;
    return queueSend(q, item, 0U, false, false);
}
BaseType_t xQueueSendToBackFromISR(QueueHandle_t q, const void *item, BaseType_t *woken) { return xQueueSendFromISR(q, item, woken); }
BaseType_t xQueueReceive(QueueHandle_t q, void *buffer, TickType_t t) { return queueReceive(q, buffer, t, true); }
BaseType_t xQueueReceiveFromISR(QueueHandle_t q, void *buffer, BaseType_t *woken)
{
    if (woken != nullptr) *woken = pdFALSE;
    return queueReceive(q, buffer, 0U, true);
}
BaseType_t xQueuePeek(QueueHandle_t q, void *buffer, TickType_t t) { return queueReceive(q, buffer, t, false); }
UBaseType_t uxQueueMessagesWaiting(QueueHandle_t q)
{
    if (q == nullptr) return 0U;
    std::lock_guard<std::mutex> guard(q->lock);
    return (UBaseType_t)q->items.size();
}
UBaseType_t uxQueueSpacesAvailable(QueueHandle_t q)
{
    if (q == nullptr) return 0U;
    std::lock_guard<std::mutex> guard(q->lock);
    return q->length - (UBaseType_t)q->items.size();
}
BaseType_t xQueueReset(QueueHandle_t q)
{
    if (q == nullptr) return pdFAIL;
    std::lock_guard<std::mutex> guard(q->lock);
    q->items.clear();
    q->changed.notify_all();
    return pdPASS;
}
} // extern "C"

// --- Semaphores ------------------------------------------------------------------------------------------

struct NivaloVirtualSemaphore
{
    std::mutex lock;
    std::condition_variable changed;
    UBaseType_t count = 0U;
    UBaseType_t maxCount = 1U;
    bool mutex = false;
    bool recursive = false;
    std::thread::id owner;
    UBaseType_t depth = 0U;
};

namespace
{
SemaphoreHandle_t makeSemaphore(UBaseType_t maxCount, UBaseType_t initial, bool isMutex, bool recursive)
{
    NivaloVirtualSemaphore *semaphore = new (std::nothrow) NivaloVirtualSemaphore();
    if (semaphore == nullptr) return nullptr;
    semaphore->maxCount = maxCount;
    semaphore->count = initial;
    semaphore->mutex = isMutex;
    semaphore->recursive = recursive;
    return semaphore;
}
} // namespace

extern "C" {
SemaphoreHandle_t xSemaphoreCreateMutex(void) { return makeSemaphore(1U, 1U, true, false); }
SemaphoreHandle_t xSemaphoreCreateRecursiveMutex(void) { return makeSemaphore(1U, 1U, true, true); }
SemaphoreHandle_t xSemaphoreCreateBinary(void) { return makeSemaphore(1U, 0U, false, false); }
SemaphoreHandle_t xSemaphoreCreateCounting(UBaseType_t maxCount, UBaseType_t initialCount)
{
    return makeSemaphore(maxCount, initialCount, false, false);
}
void vSemaphoreDelete(SemaphoreHandle_t semaphore) { delete semaphore; }

BaseType_t xSemaphoreTake(SemaphoreHandle_t s, TickType_t ticks)
{
    endIfDeleted();
    if (s == nullptr) return pdFAIL;
    std::unique_lock<std::mutex> lock(s->lock);
    if (!waitFor(lock, s->changed, ticks, [s]() { return s->count > 0U; }))
    {
        lock.unlock();
        endIfDeleted();
        return pdFAIL;
    }
    --s->count;
    if (s->mutex) s->owner = std::this_thread::get_id();
    return pdPASS;
}

BaseType_t xSemaphoreGive(SemaphoreHandle_t s)
{
    if (s == nullptr) return pdFAIL;
    std::lock_guard<std::mutex> guard(s->lock);
    if (s->count >= s->maxCount) return pdFAIL;
    ++s->count;
    s->changed.notify_all();
    return pdPASS;
}

BaseType_t xSemaphoreTakeRecursive(SemaphoreHandle_t s, TickType_t ticks)
{
    if (s == nullptr) return pdFAIL;
    std::unique_lock<std::mutex> lock(s->lock);
    if (s->depth > 0U && s->owner == std::this_thread::get_id())
    {
        ++s->depth;
        return pdPASS;
    }
    if (!waitFor(lock, s->changed, ticks, [s]() { return s->depth == 0U; })) return pdFAIL;
    s->owner = std::this_thread::get_id();
    s->depth = 1U;
    s->count = 0U;
    return pdPASS;
}

BaseType_t xSemaphoreGiveRecursive(SemaphoreHandle_t s)
{
    if (s == nullptr) return pdFAIL;
    std::lock_guard<std::mutex> guard(s->lock);
    if (s->depth == 0U || s->owner != std::this_thread::get_id()) return pdFAIL;
    if (--s->depth == 0U)
    {
        s->count = 1U;
        s->changed.notify_all();
    }
    return pdPASS;
}

BaseType_t xSemaphoreGiveFromISR(SemaphoreHandle_t s, BaseType_t *woken)
{
    if (woken != nullptr) *woken = pdFALSE;
    return xSemaphoreGive(s);
}

BaseType_t xSemaphoreTakeFromISR(SemaphoreHandle_t s, BaseType_t *woken)
{
    if (woken != nullptr) *woken = pdFALSE;
    return xSemaphoreTake(s, 0U);
}

UBaseType_t uxSemaphoreGetCount(SemaphoreHandle_t s)
{
    if (s == nullptr) return 0U;
    std::lock_guard<std::mutex> guard(s->lock);
    return s->count;
}
} // extern "C"
