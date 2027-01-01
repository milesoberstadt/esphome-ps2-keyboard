#pragma once

// FreeRTOS-shaped shim for components that must also build on the ESP8266
// Arduino core, which ships no FreeRTOS headers or symbols. This provides
// exactly the API surface ps2_keyboard uses, mapped onto single-core
// cooperative scheduling:
//  * Mutexes/binary semaphores always acquire immediately. Safe because every
//    caller runs in loop()/service context and no interrupt handler touches
//    them (the component never attaches its to_isr() pins; all PS/2 bus I/O is
//    polled with delayMicroseconds/millis timeouts).
//  * The job queue is a fixed-capacity ring buffer without locking, on the
//    same single-context argument. Capacity matches JOB_QUEUE_LENGTH (16);
//    larger creation requests fail like the real xQueueCreate boundary check.
//  * vTaskDelay sleeps in 1 ms slices and yields between them so other
//    components (and WiFi) keep making progress; this matches the component's
//    HOST_POLL_SLICE_MS = 1 polling granularity.
//  * There is no task system here: xTaskCreatePinnedToCore succeeds without
//    spawning anything, and the caller must drive work from loop() instead
//    (PS2Keyboard::service_inline() does this).

#include <stdint.h>
#include <stdlib.h>

// freertos_compat.h - cooperative single-core replacements for FreeRTOS types.
// ESPHome's generated esphome.h pulls in every component header unconditionally,
// so this file guards itself: on any target with real FreeRTOS it compiles to
// nothing, and the actual port-specific include happens in ps2_keyboard.h only
// where USE_ESP32 is absent.
#pragma once

#if defined(USE_ESP32) || defined(USE_RP2) || defined(USE_LIBRETINY) || defined(USE_ZEPHYR)
// Real FreeRTOS available - nothing to shim; the Arduino/ESP8266 cooperative
// port below is intentionally inert.

#else
#if defined(ARDUINO) || defined(USE_ESP8266)
#include <Arduino.h>
#else
// Non-Arduino fallback: declare the Arduino scheduling primitives the shim
// needs instead of pulling in a framework header that may not exist.
void delay(unsigned long);
void yield();
#endif

typedef int BaseType_t;
typedef uint32_t TickType_t;  // One tick == one millisecond in this shim.

#ifndef pdTRUE
#define pdTRUE ((BaseType_t)1)
#define pdFALSE ((BaseType_t)0)
#define pdPASS pdTRUE
#define pdFAIL pdFALSE
#endif

// The component polls with portMAX_DELAY and zero timeouts only, so both map
// to an immediate single-core acquire.
#define portMAX_DELAY ((TickType_t)0xFFFFFFFFu)
#define tskNO_AFFINITY (-1)
#define pdMS_TO_TICKS(ms) ((TickType_t)(ms))
#define portTICK_PERIOD_MS ((uint32_t)1)

struct PS2CompatSemaphore {
  // Deliberately empty: acquisition state is irrelevant on a single core with
  // no interrupt-context callers.
};
typedef PS2CompatSemaphore *SemaphoreHandle_t;

inline SemaphoreHandle_t xSemaphoreCreateMutex() {
  return (PS2CompatSemaphore *)calloc(1, sizeof(PS2CompatSemaphore));
}
inline SemaphoreHandle_t xSemaphoreCreateBinary() { return xSemaphoreCreateMutex(); }
inline void vSemaphoreDelete(SemaphoreHandle_t semaphore) { free((void *)semaphore); }
inline BaseType_t xSemaphoreTake(SemaphoreHandle_t semaphore, TickType_t ticks_to_wait) {
  (void)ticks_to_wait;
  return semaphore == nullptr ? pdFALSE : pdTRUE;
}
inline BaseType_t xSemaphoreGive(SemaphoreHandle_t semaphore) {
  (void)semaphore;
  return pdTRUE;
}

#define PS2_COMPAT_QUEUE_CAPACITY ((uint32_t)16)
struct PS2CompatQueue {
  void *items[PS2_COMPAT_QUEUE_CAPACITY];
  uint32_t length;  // Requested capacity, honoured like the real xQueueCreate.
  uint32_t head;
  uint32_t tail;
  uint32_t count;
};
typedef PS2CompatQueue *QueueHandle_t;

inline QueueHandle_t xQueueCreate(uint32_t length, uint32_t item_size) {
  (void)item_size;  // The component only ever queues sizeof(PS2Job *) items.
  if (length > PS2_COMPAT_QUEUE_CAPACITY)
    return nullptr;
  PS2CompatQueue *queue = (PS2CompatQueue *)calloc(1, sizeof(PS2CompatQueue));
  if (queue != nullptr)
    queue->length = length == 0 ? 0 : length;
  return queue;
}

// As in real FreeRTOS, `item` points at the value to queue - callers pass
// `&job`. The item is a pointer, so the value is read out of that slot: storing
// `item` itself would queue the producer's stack address and xQueueReceive()
// would later hand back a dangling pointer into a reused frame.
inline BaseType_t xQueueSend(QueueHandle_t queue, const void *item, TickType_t ticks_to_wait) {
  (void)ticks_to_wait;
  if (queue == nullptr || item == nullptr || queue->count >= queue->length)
    return pdFALSE;
  queue->items[queue->head] = *static_cast<void *const *>(item);
  queue->head = (queue->head + 1) % PS2_COMPAT_QUEUE_CAPACITY;
  queue->count++;
  return pdTRUE;
}

// Strictly non-blocking: the blocking xQueueReceive inside run_task() is never
// compiled on this target, and every receive site passes a zero timeout.
inline BaseType_t xQueueReceive(QueueHandle_t queue, void *out_item, TickType_t ticks_to_wait) {
  (void)ticks_to_wait;
  if (queue == nullptr || out_item == nullptr || queue->count == 0)
    return pdFALSE;
  // out_item is a void* pointing at the caller's pointer variable.
  *(void **)out_item = queue->items[queue->tail];
  queue->tail = (queue->tail + 1) % PS2_COMPAT_QUEUE_CAPACITY;
  queue->count--;
  return pdTRUE;
}

inline void vQueueDelete(QueueHandle_t queue) { free(queue); }

struct PS2CompatTask {};
typedef PS2CompatTask *TaskHandle_t;

// Succeeds without spawning anything. On non-ESP32 targets the component's
// loop() drives its work instead (see service_inline()).
inline BaseType_t xTaskCreatePinnedToCore(void (*task_function)(void *), const char *name, uint32_t stack_size_bytes,
                                          void *parameter, uint32_t priority, TaskHandle_t *out_handle, int core) {
  (void)task_function;
  (void)name;
  (void)stack_size_bytes;
  (void)parameter;
  (void)priority;
  (void)core;
  if (out_handle != nullptr)
    *out_handle = nullptr;
  return pdPASS;
}

inline void vTaskDelete(TaskHandle_t handle_to_delete) { (void)handle_to_delete; }

// Sleep in 1 ms slices, yielding between them so WiFi/loop coexistence and
// shutdown/host-request polling stay responsive.
inline void vTaskDelay(TickType_t ticks) {
  for (uint32_t i = 0; i < ticks; i++) {
    delay(1);
    yield();
  }
}

// std::atomic replacement for single-core targets. GCC emits out-of-line
// __atomic_* libatomic calls here (xtensa-lx106 has no atomic instructions and
// the core ships no libatomic), while every one of these values is touched only
// from loop()/service_inline() context - the component never attaches an
// interrupt on this port - so plain load/store semantics are observationally
// correct. ESP32 keeps real std::atomic via an alias in ps2_keyboard.h.
template <class T>
struct PortAtomic {
  explicit PortAtomic(T initial = T{}) : value_(initial) {}

  T load() const { return value_; }
  void store(T new_value) { value_ = new_value; }
  T exchange(T new_value) {
    T old_value = value_;
    value_ = new_value;
    return old_value;
  }
  bool compare_exchange_weak(T &current, T desired) {
    if (value_ == current) {
      value_ = desired;
      return true;
    }
    current = value_;
    return false;
  }
  T fetch_add(T delta = 1) {
    T old_value = value_;
    value_ += delta;
    return old_value;
  }

 private:
  T value_;
};
#endif // !defined(USE_ESP32) etc.
