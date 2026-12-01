/*
 * Minimal MQTT 3.1.1 client: plain TCP, QoS 0 publish/subscribe, last will.
 * Single-threaded: call mqtt_loop() regularly (e.g. every UI frame with
 * timeout 0, or in a blocking loop).
 */
#ifndef BLETRACK_MQTT_H
#define BLETRACK_MQTT_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct mqtt mqtt_t;

typedef void (*mqtt_msg_cb)(void *user, const char *topic, const uint8_t *payload, size_t len);

typedef struct {
    const char *uri;          /* mqtt://host[:port] */
    const char *client_id;
    const char *username;     /* optional */
    const char *password;     /* optional */
    const char *will_topic;   /* optional */
    const char *will_msg;
    bool        will_retain;
    int         keepalive_s;  /* default 30 */
    int         timeout_ms;   /* connect timeout, default 3000 */
} mqtt_opts_t;

mqtt_t *mqtt_new(void);
void    mqtt_free(mqtt_t *m);

/* Blocking (up to timeout_ms) TCP connect + CONNECT/CONNACK. */
bool mqtt_connect(mqtt_t *m, const mqtt_opts_t *o, char *err, int errcap);
void mqtt_disconnect(mqtt_t *m);
bool mqtt_connected(const mqtt_t *m);

bool mqtt_subscribe(mqtt_t *m, const char *filter);
bool mqtt_publish(mqtt_t *m, const char *topic, const void *data, size_t len, bool retain);

/*
 * Wait up to timeout_ms for data, dispatch received PUBLISH packets to cb,
 * keep the connection alive. Returns false if the connection was lost.
 */
bool mqtt_loop(mqtt_t *m, int timeout_ms, mqtt_msg_cb cb, void *user);

/* Last error text (after a failed call or lost connection). */
const char *mqtt_error(const mqtt_t *m);

#ifdef __cplusplus
}
#endif

#endif
