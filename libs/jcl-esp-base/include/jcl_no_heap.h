/*
 * Include LAST in every firmware source file.
 *
 * The node firmware never uses the heap: all buffers are static and sized at
 * build time. Poisoning the allocator names turns any accidental use into a
 * compile error. (ESP-IDF components such as Wi-Fi and lwIP still allocate
 * internally; this only covers our code.)
 */
#pragma once

#pragma GCC poison malloc calloc realloc free strdup strndup
#pragma GCC poison heap_caps_malloc heap_caps_calloc heap_caps_realloc
/* Dynamic FreeRTOS objects (xQueueCreate, xSemaphoreCreate* expand to these). */
#pragma GCC poison xTaskCreate xTaskCreatePinnedToCore xQueueGenericCreate xQueueCreateMutex
