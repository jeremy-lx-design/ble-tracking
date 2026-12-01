/*
 * Minimal MQTT 3.1.1 client: plain TCP, QoS 0 publish/subscribe, last will.
 * Single-threaded: call jcl_mqtt_loop() regularly (e.g. every UI frame with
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

typedef struct jcl_mqtt jcl_mqtt_t;

typedef void (*jcl_mqtt_msg_cb)(void *user, const char *topic, const uint8_t *payload, size_t len);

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
} jcl_mqtt_opts_t;

jcl_mqtt_t *jcl_mqtt_new(void);
void    jcl_mqtt_free(jcl_mqtt_t *m);

/* Blocking (up to timeout_ms) TCP connect + CONNECT/CONNACK. */
bool jcl_mqtt_connect(jcl_mqtt_t *m, const jcl_mqtt_opts_t *o, char *err, int errcap);
void jcl_mqtt_disconnect(jcl_mqtt_t *m);
bool jcl_mqtt_connected(const jcl_mqtt_t *m);

bool jcl_mqtt_subscribe(jcl_mqtt_t *m, const char *filter);
bool jcl_mqtt_publish(jcl_mqtt_t *m, const char *topic, const void *data, size_t len, bool retain);

/*
 * Wait up to timeout_ms for data, dispatch received PUBLISH packets to cb,
 * keep the connection alive. Returns false if the connection was lost.
 */
bool jcl_mqtt_loop(jcl_mqtt_t *m, int timeout_ms, jcl_mqtt_msg_cb cb, void *user);

/* Last error text (after a failed call or lost connection). */
const char *jcl_mqtt_error(const jcl_mqtt_t *m);

#ifdef __cplusplus
}
#endif

#endif
