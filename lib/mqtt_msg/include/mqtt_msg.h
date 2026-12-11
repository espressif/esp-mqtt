/*
 * SPDX-FileCopyrightText: 2014 Stephen Robinson
 *
 * SPDX-License-Identifier: BSD-3-Clause
 */

#ifndef MQTT_MSG_H
#define MQTT_MSG_H
#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
#include "esp_err.h"
#include "mqtt_common.h"

#ifdef  __cplusplus
extern "C" {
#endif

/* 7      6     5     4     3     2     1     0 */
/*|      --- Message Type----     |  DUP Flag |    QoS Level    | Retain  | */
/*                    Remaining Length                 */

enum mqtt_message_type {
    MQTT_MSG_TYPE_CONNECT = 1,
    MQTT_MSG_TYPE_CONNACK = 2,
    MQTT_MSG_TYPE_PUBLISH = 3,
    MQTT_MSG_TYPE_PUBACK = 4,
    MQTT_MSG_TYPE_PUBREC = 5,
    MQTT_MSG_TYPE_PUBREL = 6,
    MQTT_MSG_TYPE_PUBCOMP = 7,
    MQTT_MSG_TYPE_SUBSCRIBE = 8,
    MQTT_MSG_TYPE_SUBACK = 9,
    MQTT_MSG_TYPE_UNSUBSCRIBE = 10,
    MQTT_MSG_TYPE_UNSUBACK = 11,
    MQTT_MSG_TYPE_PINGREQ = 12,
    MQTT_MSG_TYPE_PINGRESP = 13,
    MQTT_MSG_TYPE_DISCONNECT = 14
};

typedef struct mqtt_message {
    size_t length;
    size_t fragmented_msg_total_length;       /*!< total len of fragmented messages (zero for all other messages) */
    size_t fragmented_msg_data_offset;        /*!< data offset of fragmented messages (zero for all other messages) */
    uint8_t *data;
    uint8_t *buffer;
    size_t buffer_length;
    size_t read_len;
    uint16_t id;
    int type;
    int qos;
} mqtt_message_t;

typedef struct mqtt_connect_info {
    char *client_id;
    char *username;
    char *password;
    char *will_topic;
    char *will_message;
    int64_t keepalive;          /*!< keepalive=0 -> keepalive is disabled */
    int will_length;
    int will_qos;
    int will_retain;
    int clean_session;
    esp_mqtt_protocol_ver_t protocol_ver;
} mqtt_connect_info_t;

static inline int mqtt_get_type(const uint8_t *buffer)
{
    return (buffer[0] & 0xf0) >> 4;
}
static inline int mqtt_get_connect_session_present(const uint8_t *buffer)
{
    return buffer[2] & 0x01;
}
static inline int mqtt_get_connect_return_code(const uint8_t *buffer)
{
    return buffer[3];
}
static inline int mqtt_get_dup(const uint8_t *buffer)
{
    return (buffer[0] & 0x08) >> 3;
}
static inline void mqtt_set_dup(uint8_t *buffer)
{
    buffer[0] |= 0x08;
}
static inline int mqtt_get_qos(const uint8_t *buffer)
{
    return (buffer[0] & 0x06) >> 1;
}
static inline int mqtt_get_retain(const uint8_t *buffer)
{
    return (buffer[0] & 0x01);
}

bool mqtt_header_complete(uint8_t *buffer, size_t buffer_length);
size_t mqtt_get_total_length(const uint8_t *buffer, size_t length, int *fixed_size_len);
char *mqtt_get_publish_topic(uint8_t *buffer, size_t *length);
char *mqtt_get_publish_data(uint8_t *buffer, size_t *length);
char *mqtt_get_suback_data(uint8_t *buffer, size_t *length);
uint16_t mqtt_get_id(uint8_t *buffer, size_t length);
int mqtt_has_valid_msg_hdr(uint8_t *buffer, size_t length);

mqtt_message_t *mqtt_msg_create(size_t buffer_length);
void mqtt_msg_destroy(mqtt_message_t *message);
esp_err_t mqtt_msg_buffer_init(mqtt_message_t *message, size_t buffer_size);
void mqtt_msg_buffer_destroy(mqtt_message_t *message);
mqtt_message_t *mqtt_msg_dup(const mqtt_message_t *message);
esp_err_t mqtt_msg_copy(mqtt_message_t *message, const mqtt_message_t *src);
esp_err_t mqtt_msg_append(mqtt_message_t *message, const uint8_t *data, size_t length);

size_t mqtt_msg_publish_required_size(const char *topic, size_t data_length, int qos);
size_t mqtt_msg_subscribe_required_size(const esp_mqtt_topic_t topic_list[], int size);
size_t mqtt_msg_unsubscribe_required_size(const char *topic);

mqtt_message_t *mqtt_msg_connect(mqtt_message_t *message, mqtt_connect_info_t *info);
mqtt_message_t *mqtt_msg_publish(mqtt_message_t *message, const char *topic, const char *data, int data_length, int qos, int retain, uint16_t message_id);
mqtt_message_t *mqtt_msg_puback(mqtt_message_t *message, uint16_t message_id);
mqtt_message_t *mqtt_msg_pubrec(mqtt_message_t *message, uint16_t message_id);
mqtt_message_t *mqtt_msg_pubrel(mqtt_message_t *message, uint16_t message_id);
mqtt_message_t *mqtt_msg_pubcomp(mqtt_message_t *message, uint16_t message_id);
mqtt_message_t *mqtt_msg_subscribe(mqtt_message_t *message, const esp_mqtt_topic_t topic_list[], int size, uint16_t message_id) __attribute__((nonnull));
mqtt_message_t *mqtt_msg_unsubscribe(mqtt_message_t *message, const char *topic, uint16_t message_id);
mqtt_message_t *mqtt_msg_pingreq(mqtt_message_t *message);
mqtt_message_t *mqtt_msg_pingresp(mqtt_message_t *message);
mqtt_message_t *mqtt_msg_disconnect(mqtt_message_t *message);
#ifdef  __cplusplus
}
#endif

#endif  /* MQTT_MSG_H */
