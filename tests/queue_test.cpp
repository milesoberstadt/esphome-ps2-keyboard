// Host-side test for the ESP8266 cooperative FreeRTOS shim.
//
// The shim's queue must behave like the real one on the point the component
// depends on: xQueueSend() receives the *address of the producer's item* and
// copies the item's value into the queue. Producers pass `&job` (a pointer to
// a stack local), so handing the producer's stack slot back to xQueueReceive()
// would return a dangling pointer into a frame that has since been reused.
#include "ps2_keyboard/freertos_compat.h"

#include <cstdint>
#include <cstdlib>
#include <iostream>

static void expect(bool condition, const char *message) {
  if (!condition) {
    std::cerr << "FAILED: " << message << '\n';
    std::abort();
  }
}

// Supplied by the Arduino core on device; the shim only declares them on hosts.
void delay(unsigned long) {}
void yield() {}

int main() {
  QueueHandle_t queue = xQueueCreate(4, sizeof(void *));
  expect(queue != nullptr, "queue creation failed");

  int first_target = 0;
  int second_target = 0;
  void *producer_slot = &first_target;

  expect(xQueueSend(queue, &producer_slot, 0) == pdTRUE, "send 1 rejected");
  producer_slot = &second_target;
  expect(xQueueSend(queue, &producer_slot, 0) == pdTRUE, "send 2 rejected");

  void *received = nullptr;
  expect(xQueueReceive(queue, &received, 0) == pdTRUE, "receive 1 rejected");
  expect(received == &first_target,
         "receive returned the producer's stack slot instead of the queued pointer");
  expect(xQueueReceive(queue, &received, 0) == pdTRUE, "receive 2 rejected");
  expect(received == &second_target, "receive returned the wrong queued pointer");

  // Empty queue: non-blocking receive reports failure instead of a stale item.
  received = reinterpret_cast<void *>(0x1);
  expect(xQueueReceive(queue, &received, 0) == pdFALSE, "receive on empty queue succeeded");
  expect(received == reinterpret_cast<void *>(0x1), "failed receive wrote to the output");

  // Capacity boundary matches xQueueCreate's request.
  for (int i = 0; i < 4; i++)
    expect(xQueueSend(queue, &producer_slot, 0) == pdTRUE, "send within capacity rejected");
  expect(xQueueSend(queue, &producer_slot, 0) == pdFALSE, "send past capacity accepted");

  vQueueDelete(queue);
  std::cout << "queue_test passed\n";
  return 0;
}
