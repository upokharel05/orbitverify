// rtos.cpp: see rtos.h. All objects are static: no FreeRTOS heap exists.
#include "tasks/rtos.h"

#include <atomic>

#include "semphr.h"
#include "config/params.h"

namespace ov::rtos {
namespace {

constexpr TickType_t kLockTimeoutTicks = pdMS_TO_TICKS(5);
constexpr UBaseType_t kEventQueueLen = 16;
constexpr UBaseType_t kModeRequestQueueLen = 8;
constexpr UBaseType_t kCmdQueueLen = 8;
constexpr int kMaxSubscribers = 16;

// ---- Data store ----
SystemState g_state;
StaticSemaphore_t g_mutex_buf;
SemaphoreHandle_t g_mutex = nullptr;

// ---- Queues (storage arrays + control blocks, all static) ----
uint8_t g_event_storage[kEventQueueLen * sizeof(EventFrame)];
StaticQueue_t g_event_qbuf;
QueueHandle_t g_event_q = nullptr;

uint8_t g_modereq_storage[kModeRequestQueueLen * sizeof(ModeRequest)];
StaticQueue_t g_modereq_qbuf;
QueueHandle_t g_modereq_q = nullptr;

uint8_t g_cmd_storage[kCmdQueueLen * sizeof(CommandFrame)];
StaticQueue_t g_cmd_qbuf;
QueueHandle_t g_cmd_q = nullptr;

std::atomic<uint32_t> g_events_dropped{0};

// ---- Sat-second subscribers ----
TaskHandle_t g_subscribers[kMaxSubscribers] = {};
std::atomic<int> g_subscriber_count{0};
std::atomic<float> g_speed{params::kDefaultSpeedFactor};

}  // namespace

bool init() {
    g_mutex = xSemaphoreCreateMutexStatic(&g_mutex_buf);
    g_event_q = xQueueCreateStatic(kEventQueueLen, sizeof(EventFrame), g_event_storage, &g_event_qbuf);
    g_modereq_q = xQueueCreateStatic(kModeRequestQueueLen, sizeof(ModeRequest), g_modereq_storage,
                                     &g_modereq_qbuf);
    g_cmd_q = xQueueCreateStatic(kCmdQueueLen, sizeof(CommandFrame), g_cmd_storage, &g_cmd_qbuf);
    return g_mutex != nullptr && g_event_q != nullptr && g_modereq_q != nullptr && g_cmd_q != nullptr;
}

bool ds_lock() { return xSemaphoreTake(g_mutex, kLockTimeoutTicks) == pdTRUE; }
void ds_unlock() { xSemaphoreGive(g_mutex); }
SystemState& ds_ref() { return g_state; }

bool ds_read(SystemState& out) {
    if (!ds_lock()) return false;
    out = g_state;  // a plain struct copy: fast, and the lock is released right after
    ds_unlock();
    return true;
}

bool post_event(const EventFrame& e) {
    if (xQueueSend(g_event_q, &e, 0) != pdTRUE) {
        g_events_dropped.fetch_add(1, std::memory_order_relaxed);
        return false;
    }
    return true;
}

bool take_event(EventFrame& out) { return xQueueReceive(g_event_q, &out, 0) == pdTRUE; }
uint32_t events_dropped() { return g_events_dropped.load(std::memory_order_relaxed); }
QueueHandle_t mode_request_queue() { return g_modereq_q; }
QueueHandle_t cmd_queue() { return g_cmd_q; }

void subscribe_sat_second(TaskHandle_t task) {
    // Called by each task once at start-up, before the first sat-second matters.
    const int i = g_subscriber_count.load();
    if (task != nullptr && i < kMaxSubscribers) {
        g_subscribers[i] = task;
        g_subscriber_count.store(i + 1);
    }
}

void notify_new_sat_second() {
    const int n = g_subscriber_count.load();
    for (int i = 0; i < n; ++i) {
        xTaskNotifyGive(g_subscribers[i]);
    }
}

void set_speed_factor(float speed) {
    if (speed > 0.0f) g_speed.store(speed);
}

bool wait_for_sat_second() {
    // Stale timeout in real time = kSensorStaleSatS / speed. At least 2 ticks,
    // so a high speed can't turn it into a busy loop.
    const double real_ms = params::kSensorStaleSatS * 1000.0 / static_cast<double>(g_speed.load());
    TickType_t ticks = pdMS_TO_TICKS(static_cast<uint32_t>(real_ms));
    if (ticks < 2) ticks = 2;
    // pdTRUE: clear the count, so if two sat-seconds piled up we run once, on the latest data.
    return ulTaskNotifyTake(pdTRUE, ticks) > 0;
}

}  // namespace ov::rtos
