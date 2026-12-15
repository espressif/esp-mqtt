/*
 * SPDX-FileCopyrightText: 2025-2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include <stdlib.h>
#include <string.h>
#include "mqtt5_msg.h"
#include "esp_err.h"
#include "mqtt_common.h"
#include "platform.h"
#include "esp_log.h"
#include "sys/queue.h"

#define MQTT5_MAX_FIXED_HEADER_SIZE 5
#define MQTT5_MAX_REMAINING_LENGTH (((1U << 28) - 1))
#define MQTT5_MAX_PROPERTY_STRING_LEN (16 * 1024)

static const char *TAG = "mqtt5_msg";

#define APPEND_CHECK(a, ret)  if(a == -1) {                         \
        ESP_LOGE(TAG,"%s(%d) fail",__FUNCTION__, __LINE__);      \
        return (ret);                                           \
        }
#define MQTT5_SHARED_SUB_PREFIX "$share/"
#define MQTT5_CONVERT_ONE_BYTE_TO_FOUR(i, a, b, c, d) i = (a << 24); \
                                                      i |= (b << 16); \
                                                      i |= (c << 8); \
                                                      i |= d;

#define MQTT5_CONVERT_ONE_BYTE_TO_TWO(i, a, b)        i = (a << 8); \
                                                      i |= b;

#define MQTT5_CONVERT_TWO_BYTE(i, a)                  i = (a >> 8) & 0xff; \
                                                      i = a & 0xff;

typedef struct mqtt5_user_property {
    char *key;
    char *value;
    STAILQ_ENTRY(mqtt5_user_property) next;
} mqtt5_user_property_t;
STAILQ_HEAD(mqtt5_user_property_list_t, mqtt5_user_property);

enum mqtt5_connect_flag {
    MQTT5_CONNECT_FLAG_USERNAME = 1 << 7,
    MQTT5_CONNECT_FLAG_PASSWORD = 1 << 6,
    MQTT5_CONNECT_FLAG_WILL_RETAIN = 1 << 5,
    MQTT5_CONNECT_FLAG_WILL = 1 << 2,
    MQTT5_CONNECT_FLAG_CLEAN_SESSION = 1 << 1
};

static bool generate_variable_len(size_t len, uint8_t *len_bytes, uint8_t *encoded_lens)
{
    uint8_t bytes = 0;

    do {
        if (bytes >= 4) {
            *len_bytes = 0;
            return false;
        }

        uint8_t i = len % 128;
        len /= 128;

        if (len > 0) {
            i |= 0x80;
        }

        encoded_lens[bytes ++] = i;
    } while (len > 0);

    *len_bytes = bytes;
    return true;
}

static size_t get_variable_len(uint8_t *buffer, size_t offset, size_t buffer_length, uint8_t *len_bytes)
{
    *len_bytes = 0;
    size_t len = 0, i = 0;

    // MQTT Variable Byte Integer is max 4 bytes (MQTT v5 spec).
    // Limit decoding to 4 bytes to avoid undefined shift behavior on malformed inputs.
    for (i = offset; i < buffer_length && (i - offset) < 4; i ++) {
        len += ((size_t)(buffer[i] & 0x7f)) << (7 * (i - offset));

        if ((buffer[i] & 0x80) == 0) {
            i ++;
            break;
        }
    }

    if (i == offset || (buffer[i - 1] & 0x80)) {
        *len_bytes = 0;
        return 0;
    }

    *len_bytes = i - offset;
    return len;
}

static bool mqtt5_property_has_bytes(size_t property_offset, size_t needed, size_t property_len)
{
    return property_offset <= property_len && needed <= (property_len - property_offset);
}

static int update_property_len_value(mqtt_message_t *message, size_t property_len, int property_offset)
{
    uint8_t encoded_lens[4] = {0}, len_bytes = 0;
    size_t len = property_len, message_offset = property_offset + property_len;

    if (!generate_variable_len(len, &len_bytes, encoded_lens)) {
        return -1;
    }

    int offset = len_bytes - 1;
    message->length += offset;

    if (message->length > message->buffer_length) {
        return -1;
    }

    if (offset > 0) {
        for (int i = 0; i < property_len; i ++) {
            message->buffer[message_offset + offset] = message->buffer[message_offset];
            message_offset --;
        }
    }

    for (int i = 0; i < len_bytes; i ++) {
        message->buffer[property_offset ++] = encoded_lens[i];
    }

    return offset;
}

static int append_property(mqtt_message_t *message, uint8_t property_type, uint8_t len_occupy, const char *data,
                           size_t data_len)
{
    if ((message->length + len_occupy + (data ? data_len : 0) + (property_type ? 1 : 0)) >
            message->buffer_length) {
        return -1;
    }

    size_t origin_message_len = message->length;

    if (property_type) {
        message->buffer[message->length ++] = property_type;
    }

    if (len_occupy == 0) {
        uint8_t encoded_lens[4] = {0}, len_bytes = 0;

        if (!generate_variable_len(data_len, &len_bytes, encoded_lens)) {
            message->length = origin_message_len;
            return -1;
        }

        for (int j = 0; j < len_bytes; j ++) {
            message->buffer[message->length ++] = encoded_lens[j];
        }
    } else {
        for (int i = 1; i <= len_occupy; i ++) {
            message->buffer[message->length ++] = (data_len >> (8 * (len_occupy - i))) & 0xff;
        }
    }

    if (data) {
        memcpy(message->buffer + message->length, data, data_len);
        message->length += data_len;
    }

    return message->length - origin_message_len;
}

static int append_joined_string(mqtt_message_t *message, uint8_t property_type, const char *const parts[],
                                size_t part_count)
{
    size_t len = 0;

    for (size_t i = 0; i < part_count; i++) {
        len += strlen(parts[i]);

        if (len > UINT16_MAX) {
            return -1;
        }
    }

    if (append_property(message, property_type, 2, NULL, len) == -1) {
        return -1;
    }

    if (message->length + len > message->buffer_length) {
        return -1;
    }

    for (size_t i = 0; i < part_count; i++) {
        size_t part_len = strlen(parts[i]);
        memcpy(message->buffer + message->length, parts[i], part_len);
        message->length += part_len;
    }

    return 0;
}

static uint16_t append_message_id(mqtt_message_t *message, uint16_t message_id)
{
    if (message_id == 0 || message->length + 2 > message->buffer_length) {
        return 0;
    }

    MQTT5_CONVERT_TWO_BYTE(message->buffer[message->length ++], message_id)
    return message_id;
}

static int init_message(mqtt_message_t *message)
{
    message->length = MQTT5_MAX_FIXED_HEADER_SIZE;
    return MQTT5_MAX_FIXED_HEADER_SIZE;
}

static mqtt_message_t *fail_message(mqtt_message_t *message)
{
    message->data = message->buffer;
    message->length = 0;
    return message;
}

static mqtt_message_t *fini_message(mqtt_message_t *message, int type, int dup, int qos, int retain)
{
    int message_length = message->length - MQTT5_MAX_FIXED_HEADER_SIZE;
    int total_length = message_length;
    uint8_t encoded_lens[4] = {0}, len_bytes = 0;

    // Check if we have fragmented message and update total_len
    if (message->fragmented_msg_total_length) {
        total_length = message->fragmented_msg_total_length - MQTT5_MAX_FIXED_HEADER_SIZE;
    }

    // Encode MQTT message length
    if (total_length < 0 || !generate_variable_len((size_t)total_length, &len_bytes, encoded_lens)) {
        return fail_message(message);
    }

    // Sanity check for MQTT header
    if (len_bytes + 1 > MQTT5_MAX_FIXED_HEADER_SIZE) {
        return fail_message(message);
    }

    // Save the header bytes
    message->length = message_length + len_bytes + 1; // msg len + encoded_size len + type (1 byte)
    int offs = MQTT5_MAX_FIXED_HEADER_SIZE - 1 - len_bytes;
    message->data = message->buffer + offs;
    message->fragmented_msg_data_offset -= offs;
    // type byte
    message->buffer[offs ++] = ((type & 0x0f) << 4) | ((dup & 1) << 3) | ((qos & 3) << 1) | (retain & 1);

    // length bytes
    for (int j = 0; j < len_bytes; j ++) {
        message->buffer[offs ++] = encoded_lens[j];
    }

    return message;
}

esp_err_t mqtt5_msg_set_user_property(mqtt5_user_property_handle_t *user_property_list, const char *key, size_t key_len,
                                      const char *value, size_t value_len)
{
    if (!*user_property_list) {
        *user_property_list = mqtt5_msg_create_user_property_list();
        ESP_MEM_CHECK(TAG, *user_property_list, return ESP_FAIL);
    }

    mqtt5_user_property_item_t user_property_item = calloc(1, sizeof(mqtt5_user_property_t));
    ESP_MEM_CHECK(TAG, user_property_item, return ESP_FAIL;);
    user_property_item->key = calloc(1, key_len + 1);
    ESP_MEM_CHECK(TAG, user_property_item->key, {
        free(user_property_item);
        return ESP_FAIL;
    });
    memcpy(user_property_item->key, key, key_len);
    user_property_item->key[key_len] = '\0';
    user_property_item->value = calloc(1, value_len + 1);
    ESP_MEM_CHECK(TAG, user_property_item->value, {
        free(user_property_item->key);
        free(user_property_item);
        return ESP_FAIL;
    });
    memcpy(user_property_item->value, value, value_len);
    user_property_item->value[value_len] = '\0';
    STAILQ_INSERT_TAIL(*user_property_list, user_property_item, next);
    return ESP_OK;
}

static mqtt5_user_property_handle_t mqtt5_msg_parse_user_property(uint8_t *buffer, size_t buffer_length)
{
    mqtt5_user_property_handle_t user_property = NULL;
    uint8_t *property = buffer;
    uint16_t property_offset = 0, len = 0;

    while (property_offset < buffer_length) {
        uint8_t property_id = property[property_offset ++];

        switch (property_id) {
        case MQTT5_PROPERTY_REASON_STRING: //only print now
            if (!mqtt5_property_has_bytes(property_offset, 2, buffer_length)) {
                goto err;
            }

            MQTT5_CONVERT_ONE_BYTE_TO_TWO(len, property[property_offset ++], property[property_offset ++])

            if (len > MQTT5_MAX_PROPERTY_STRING_LEN || !mqtt5_property_has_bytes(property_offset, len, buffer_length)) {
                goto err;
            }

            ESP_LOGD(TAG, "MQTT5_PROPERTY_REASON_STRING %.*s", len, &property[property_offset]);
            property_offset += len;
            continue;

        case MQTT5_PROPERTY_USER_PROPERTY: {
            uint8_t *key = NULL, *value = NULL;
            size_t key_len = 0, value_len = 0;

            if (!mqtt5_property_has_bytes(property_offset, 2, buffer_length)) {
                goto err;
            }

            MQTT5_CONVERT_ONE_BYTE_TO_TWO(len, property[property_offset ++], property[property_offset ++])

            if (len > MQTT5_MAX_PROPERTY_STRING_LEN || !mqtt5_property_has_bytes(property_offset, len, buffer_length)) {
                goto err;
            }

            key = &property[property_offset];
            key_len = len;
            ESP_LOGD(TAG, "MQTT5_PROPERTY_USER_PROPERTY key: %.*s", key_len, (char *)key);
            property_offset += len;

            if (!mqtt5_property_has_bytes(property_offset, 2, buffer_length)) {
                goto err;
            }

            MQTT5_CONVERT_ONE_BYTE_TO_TWO(len, property[property_offset ++], property[property_offset ++])

            if (len > MQTT5_MAX_PROPERTY_STRING_LEN || !mqtt5_property_has_bytes(property_offset, len, buffer_length)) {
                goto err;
            }

            value = &property[property_offset];
            value_len = len;
            ESP_LOGD(TAG, "MQTT5_PROPERTY_USER_PROPERTY value: %.*s", value_len, (char *)value);
            property_offset += len;
            /* False positive: user_porperty is released at err or returned to the caller.
             * The analyzer cannot track its cleanup across the translation-unit boundary. */
#pragma GCC diagnostic push
#ifdef __clang__
#pragma GCC diagnostic ignored "-Wunknown-warning-option"
#endif
#pragma GCC diagnostic ignored "-Wanalyzer-malloc-leak"

            if (mqtt5_msg_set_user_property(&user_property, (char *)key, key_len, (char *)value, value_len) != ESP_OK) {
                ESP_LOGE(TAG, "mqtt5_msg_set_user_property fail");
                goto err;
            }

            continue;
        }

        default:
            ESP_LOGW(TAG, "Unknown property id 0x%02x", property_id);
            goto err;
        }
    }

    return user_property;
err:
    mqtt5_msg_delete_user_property(user_property);
    return NULL;
}

uint16_t mqtt5_get_id(uint8_t *buffer, size_t length)
{
    int topiclen = 0;
    uint8_t len_bytes = 0;
    size_t offset = 1;

    if (length < 2) {
        return 0;
    }

    get_variable_len(buffer, offset, length, &len_bytes);

    if (len_bytes == 0) {
        return 0;
    }

    offset += len_bytes;

    if (offset + 2 > length) {
        return 0;
    }

    switch (mqtt5_get_type(buffer)) {
    case MQTT_MSG_TYPE_PUBLISH: {
        MQTT5_CONVERT_ONE_BYTE_TO_TWO(topiclen, buffer[offset++], buffer[offset++])

        if ((size_t)topiclen > length - offset) {
            return 0;
        }

        offset += topiclen;

        if (mqtt_get_qos(buffer) == 0) {
            return 0;
        }

        if (offset + 2 > length) {
            return 0;
        }

        return (buffer[offset] << 8) | buffer[offset + 1];
    }

    case MQTT_MSG_TYPE_PUBACK:
    case MQTT_MSG_TYPE_PUBREC:
    case MQTT_MSG_TYPE_PUBREL:
    case MQTT_MSG_TYPE_PUBCOMP:
    case MQTT_MSG_TYPE_SUBACK:
    case MQTT_MSG_TYPE_UNSUBACK:
    case MQTT_MSG_TYPE_SUBSCRIBE:
    case MQTT_MSG_TYPE_UNSUBSCRIBE: {
        return (buffer[offset] << 8) | buffer[offset + 1];
    }

    default:
        return 0;
    }
}

char *mqtt5_get_publish_property_payload(uint8_t *buffer, size_t buffer_length, char **msg_topic, size_t *msg_topic_len,
                                         esp_mqtt5_publish_resp_property_t *resp_property, uint16_t *property_len, size_t *payload_len,
                                         mqtt5_user_property_handle_t *user_property)
{
    *user_property = NULL;
    *msg_topic = NULL;
    *msg_topic_len = 0;
    *property_len = 0;
    *payload_len = 0;

    if (buffer_length < 2) {
        return NULL;
    }

    uint8_t len_bytes = 0;
    size_t offset = 1;
    size_t totlen = get_variable_len(buffer, offset, buffer_length, &len_bytes);

    if (len_bytes == 0) {
        return NULL;
    }

    offset += len_bytes;

    if (totlen > SIZE_MAX - offset || offset + 2 > buffer_length) {
        return NULL;
    }

    totlen += offset;
    size_t available_end = totlen <= buffer_length ? totlen : buffer_length;

    if (offset + 2 > available_end) {
        return NULL;
    }

    size_t topic_len = buffer[offset ++] << 8;
    topic_len |= buffer[offset ++] & 0xff;

    if (topic_len > available_end - offset) {
        return NULL;
    }

    *msg_topic = (char *)(buffer + offset);
    *msg_topic_len = topic_len;
    offset += topic_len;

    if (offset >= available_end) {
        return NULL;
    }

    if (mqtt5_get_qos(buffer) > 0) {
        if (offset + 2 >= available_end) {
            return NULL;
        }

        offset += 2; // skip the message id
    }

    *property_len = get_variable_len(buffer, offset, available_end, &len_bytes);

    if (len_bytes == 0) {
        return NULL;
    }

    offset += len_bytes;

    if (offset > available_end || *property_len > (available_end - offset)) {
        return NULL;
    }

    uint16_t len = 0, property_offset = 0;
    uint8_t *property = (buffer + offset);

    while (property_offset < *property_len) {
        uint8_t property_id = property[property_offset ++];

        switch (property_id) {
        case MQTT5_PROPERTY_PAYLOAD_FORMAT_INDICATOR:
            if (!mqtt5_property_has_bytes(property_offset, 1, *property_len)) {
                return NULL;
            }

            resp_property->payload_format_indicator = property[property_offset ++];
            ESP_LOGD(TAG, "MQTT5_PROPERTY_PAYLOAD_FORMAT_INDICATOR %d", resp_property->payload_format_indicator);
            continue;

        case MQTT5_PROPERTY_MESSAGE_EXPIRY_INTERVAL:
            if (!mqtt5_property_has_bytes(property_offset, 4, *property_len)) {
                return NULL;
            }

            MQTT5_CONVERT_ONE_BYTE_TO_FOUR(resp_property->message_expiry_interval, property[property_offset ++],
                                           property[property_offset ++], property[property_offset ++], property[property_offset ++])
            ESP_LOGD(TAG, "MQTT5_PROPERTY_MESSAGE_EXPIRY_INTERVAL %"PRIu32, resp_property->message_expiry_interval);
            continue;

        case MQTT5_PROPERTY_TOPIC_ALIAS:
            if (!mqtt5_property_has_bytes(property_offset, 2, *property_len)) {
                return NULL;
            }

            MQTT5_CONVERT_ONE_BYTE_TO_TWO(resp_property->topic_alias, property[property_offset ++], property[property_offset ++])
            ESP_LOGD(TAG, "MQTT5_PROPERTY_TOPIC_ALIAS %d", resp_property->topic_alias);
            continue;

        case MQTT5_PROPERTY_RESPONSE_TOPIC:
            if (!mqtt5_property_has_bytes(property_offset, 2, *property_len)) {
                return NULL;
            }

            MQTT5_CONVERT_ONE_BYTE_TO_TWO(resp_property->response_topic_len, property[property_offset ++],
                                          property[property_offset ++])

            if (resp_property->response_topic_len > MQTT5_MAX_PROPERTY_STRING_LEN ||
                    !mqtt5_property_has_bytes(property_offset, resp_property->response_topic_len, *property_len)) {
                return NULL;
            }

            resp_property->response_topic = (char *)(property + property_offset);
            property_offset += resp_property->response_topic_len;
            ESP_LOGD(TAG, "MQTT5_PROPERTY_RESPONSE_TOPIC %.*s", resp_property->response_topic_len, resp_property->response_topic);
            continue;

        case MQTT5_PROPERTY_CORRELATION_DATA:
            if (!mqtt5_property_has_bytes(property_offset, 2, *property_len)) {
                return NULL;
            }

            MQTT5_CONVERT_ONE_BYTE_TO_TWO(resp_property->correlation_data_len, property[property_offset ++],
                                          property[property_offset ++])

            if (resp_property->correlation_data_len > MQTT5_MAX_PROPERTY_STRING_LEN ||
                    !mqtt5_property_has_bytes(property_offset, resp_property->correlation_data_len, *property_len)) {
                return NULL;
            }

            resp_property->correlation_data = (char *)(property + property_offset);
            property_offset += resp_property->correlation_data_len;
            ESP_LOGD(TAG, "MQTT5_PROPERTY_CORRELATION_DATA length %d", resp_property->correlation_data_len);
            continue;

        case MQTT5_PROPERTY_SUBSCRIBE_IDENTIFIER:
            resp_property->subscribe_id = get_variable_len(property, property_offset, *property_len, &len_bytes);

            if (len_bytes == 0 || !mqtt5_property_has_bytes(property_offset, len_bytes, *property_len)) {
                return NULL;
            }

            property_offset += len_bytes;
            ESP_LOGD(TAG, "MQTT5_PROPERTY_SUBSCRIBE_IDENTIFIER %"PRIu32, resp_property->subscribe_id);
            continue;

        case MQTT5_PROPERTY_CONTENT_TYPE:
            if (!mqtt5_property_has_bytes(property_offset, 2, *property_len)) {
                return NULL;
            }

            MQTT5_CONVERT_ONE_BYTE_TO_TWO(resp_property->content_type_len, property[property_offset ++],
                                          property[property_offset ++])

            if (resp_property->content_type_len > MQTT5_MAX_PROPERTY_STRING_LEN ||
                    !mqtt5_property_has_bytes(property_offset, resp_property->content_type_len, *property_len)) {
                return NULL;
            }

            resp_property->content_type = (char *)(property + property_offset);
            property_offset += resp_property->content_type_len;
            ESP_LOGD(TAG, "MQTT5_PROPERTY_CONTENT_TYPE  %.*s", resp_property->content_type_len, resp_property->content_type);
            continue;

        case MQTT5_PROPERTY_USER_PROPERTY: {
            uint8_t *key = NULL, *value = NULL;
            size_t key_len = 0, value_len = 0;

            if (!mqtt5_property_has_bytes(property_offset, 2, *property_len)) {
                return NULL;
            }

            MQTT5_CONVERT_ONE_BYTE_TO_TWO(len, property[property_offset ++], property[property_offset ++])

            if (len > MQTT5_MAX_PROPERTY_STRING_LEN || !mqtt5_property_has_bytes(property_offset, len, *property_len)) {
                return NULL;
            }

            key = &property[property_offset];
            key_len = len;
            ESP_LOGD(TAG, "MQTT5_PROPERTY_USER_PROPERTY key: %.*s", key_len, (char *)key);
            property_offset += len;

            if (!mqtt5_property_has_bytes(property_offset, 2, *property_len)) {
                return NULL;
            }

            MQTT5_CONVERT_ONE_BYTE_TO_TWO(len, property[property_offset ++], property[property_offset ++])

            if (len > MQTT5_MAX_PROPERTY_STRING_LEN || !mqtt5_property_has_bytes(property_offset, len, *property_len)) {
                return NULL;
            }

            value = &property[property_offset];
            value_len = len;
            ESP_LOGD(TAG, "MQTT5_PROPERTY_USER_PROPERTY value: %.*s", value_len, (char *)value);
            property_offset += len;

            if (mqtt5_msg_set_user_property(user_property, (char *)key, key_len, (char *)value, value_len) != ESP_OK) {
                mqtt5_msg_delete_user_property(*user_property);
                *user_property = NULL;
                ESP_LOGE(TAG, "mqtt5_msg_set_user_property fail");
                return NULL;
            }

            continue;
        }

        case MQTT5_PROPERTY_REASON_STRING: //only print now
            if (!mqtt5_property_has_bytes(property_offset, 2, *property_len)) {
                return NULL;
            }

            MQTT5_CONVERT_ONE_BYTE_TO_TWO(len, property[property_offset ++], property[property_offset ++])

            if (len > MQTT5_MAX_PROPERTY_STRING_LEN || !mqtt5_property_has_bytes(property_offset, len, *property_len)) {
                return NULL;
            }

            ESP_LOGD(TAG, "MQTT5_PROPERTY_REASON_STRING %.*s", len, &property[property_offset]);
            property_offset += len;
            continue;

        default:
            ESP_LOGW(TAG, "Unknown publish property id 0x%02x", property_id);
            return NULL;
        }
    }

    offset += property_offset;

    if (offset > available_end) {
        return NULL;
    }

    *payload_len = available_end - offset;
    return (char *)(buffer + offset);
}

char *mqtt5_get_suback_data(uint8_t *buffer, size_t *length, mqtt5_user_property_handle_t *user_property)
{
    if (*user_property) {
        ESP_LOGE(TAG, "user_property not freed before mqtt5_get_suback_data");
        mqtt5_msg_delete_user_property(*user_property);
        *user_property = NULL;
    }

    if (*length < 2) {
        *length = 0;
        return NULL;
    }

    uint8_t len_bytes = 0;
    size_t offset = 1;
    size_t totlen = get_variable_len(buffer, offset, *length, &len_bytes);

    if (len_bytes == 0 || totlen > SIZE_MAX - offset) {
        *length = 0;
        return NULL;
    }

    offset += len_bytes;
    totlen += offset;

    if (totlen > *length) {
        *length = 0;
        return NULL;
    }

    if (offset + 2 > totlen) {
        *length = 0;
        return NULL;
    }

    offset += 2; // skip the message id

    if (offset >= totlen) {
        *length = 0;
        return NULL;
    }

    size_t property_len = get_variable_len(buffer, offset, totlen, &len_bytes);

    if (len_bytes == 0) {
        *length = 0;
        return NULL;
    }

    offset += len_bytes;

    if (property_len > (totlen - offset)) {
        *length = 0;
        return NULL;
    }

    *user_property = mqtt5_msg_parse_user_property(buffer + offset, property_len);
    offset += property_len;

    if (offset >= totlen) {
        mqtt5_msg_delete_user_property(*user_property);
        *user_property = NULL;
        *length = 0;
        return NULL;
    }

    *length = totlen - offset;
    return (char *)(buffer + offset);
}

char *mqtt5_get_puback_data(uint8_t *buffer, size_t *length, mqtt5_user_property_handle_t *user_property)
{
    if (*user_property) {
        ESP_LOGE(TAG, "user_property not freed before mqtt5_get_puback_data");
        mqtt5_msg_delete_user_property(*user_property);
        *user_property = NULL;
    }

    if (*length < 2) {
        *length = 0;
        return NULL;
    }

    uint8_t len_bytes = 0;
    size_t offset = 1;
    size_t totlen = get_variable_len(buffer, offset, *length, &len_bytes);

    if (len_bytes == 0 || totlen > SIZE_MAX - offset) {
        *length = 0;
        return NULL;
    }

    offset += len_bytes;
    totlen += offset;

    if (totlen > *length || offset + 2 > totlen) {
        *length = 0;
        return NULL;
    }

    offset += 2; // skip the message id

    if (offset >= totlen) {
        *length = 0;
        return NULL;
    }

    *length = 1;
    char *data = (char *)(buffer + offset);
    offset++;

    if (offset < totlen) {
        size_t property_len = get_variable_len(buffer, offset, totlen, &len_bytes);

        if (len_bytes == 0) {
            *length = 0;
            return NULL;
        }

        offset += len_bytes;

        if (property_len > (totlen - offset)) {
            *length = 0;
            return NULL;
        }

        *user_property = mqtt5_msg_parse_user_property(buffer + offset, property_len);
    }

    return data;
}

mqtt_message_t *mqtt5_msg_connect(mqtt_message_t *message, mqtt_connect_info_t *info,
                                  esp_mqtt5_connection_property_storage_t *property, esp_mqtt5_connection_will_property_storage_t *will_property)
{
    init_message(message);
    message->buffer[message->length ++] = 0;                         // Variable header length MSB
    /* Defaults to protocol version 5 values */
    message->buffer[message->length ++] = 4;                         // Variable header length LSB
    memcpy(&message->buffer[message->length], "MQTT", 4);           // Protocol name
    message->length += 4;
    message->buffer[message->length ++] = 5;                         // Protocol version
    int flags_offset = message->length;
    message->buffer[message->length ++] = 0;                         // Flags
    MQTT5_CONVERT_TWO_BYTE(message->buffer[message->length ++], info->keepalive) // Keep-alive

    if (info->clean_session) {
        message->buffer[flags_offset] |= MQTT5_CONNECT_FLAG_CLEAN_SESSION;
    }

    //Add properties
    int properties_offset = message->length;
    message->length ++;

    if (property->session_expiry_interval) {
        APPEND_CHECK(append_property(message, MQTT5_PROPERTY_SESSION_EXPIRY_INTERVAL, 4, NULL,
                                     property->session_expiry_interval), fail_message(message));
    }

    if (property->maximum_packet_size) {
        APPEND_CHECK(append_property(message, MQTT5_PROPERTY_MAXIMUM_PACKET_SIZE, 4, NULL, property->maximum_packet_size),
                     fail_message(message));
    }

    if (property->receive_maximum) {
        APPEND_CHECK(append_property(message, MQTT5_PROPERTY_RECEIVE_MAXIMUM, 2, NULL, property->receive_maximum),
                     fail_message(message));
    }

    if (property->topic_alias_maximum) {
        APPEND_CHECK(append_property(message, MQTT5_PROPERTY_TOPIC_ALIAS_MAXIMIM, 2, NULL, property->topic_alias_maximum),
                     fail_message(message));
    }

    if (property->request_resp_info) {
        APPEND_CHECK(append_property(message, MQTT5_PROPERTY_REQUEST_RESP_INFO, 1, NULL, 1), fail_message(message));
    }

    if (property->request_problem_info) {
        APPEND_CHECK(append_property(message, MQTT5_PROPERTY_REQUEST_PROBLEM_INFO, 1, NULL, 1), fail_message(message));
    }

    if (property->user_property) {
        mqtt5_user_property_item_t item;
        STAILQ_FOREACH(item, property->user_property, next) {
            APPEND_CHECK(append_property(message, MQTT5_PROPERTY_USER_PROPERTY, 2, item->key, strlen(item->key)),
                         fail_message(message));
            APPEND_CHECK(append_property(message, 0, 2, item->value, strlen(item->value)), fail_message(message));
        }
    }

    APPEND_CHECK(update_property_len_value(message, message->length - properties_offset - 1,
                                           properties_offset), fail_message(message));

    if (info->client_id != NULL && info->client_id[0] != '\0') {
        APPEND_CHECK(append_property(message, 0, 2, info->client_id, strlen(info->client_id)), fail_message(message));
    } else {
        APPEND_CHECK(append_property(message, 0, 2, NULL, 0), fail_message(message));
    }

    //Add will properties
    if (info->will_topic != NULL && info->will_topic[0] != '\0') {
        properties_offset = message->length;
        message->length ++;

        if (will_property->will_delay_interval) {
            APPEND_CHECK(append_property(message, MQTT5_PROPERTY_WILL_DELAY_INTERVAL, 4, NULL,
                                         will_property->will_delay_interval), fail_message(message));
        }

        if (will_property->payload_format_indicator) {
            APPEND_CHECK(append_property(message, MQTT5_PROPERTY_PAYLOAD_FORMAT_INDICATOR, 1, NULL, 1),
                         fail_message(message));
        }

        if (will_property->message_expiry_interval) {
            APPEND_CHECK(append_property(message, MQTT5_PROPERTY_MESSAGE_EXPIRY_INTERVAL, 4, NULL,
                                         will_property->message_expiry_interval), fail_message(message));
        }

        if (will_property->content_type) {
            APPEND_CHECK(append_property(message, MQTT5_PROPERTY_CONTENT_TYPE, 2, will_property->content_type,
                                         strlen(will_property->content_type)), fail_message(message));
        }

        if (will_property->response_topic) {
            APPEND_CHECK(append_property(message, MQTT5_PROPERTY_RESPONSE_TOPIC, 2, will_property->response_topic,
                                         strlen(will_property->response_topic)), fail_message(message));
        }

        if (will_property->correlation_data && will_property->correlation_data_len) {
            APPEND_CHECK(append_property(message, MQTT5_PROPERTY_CORRELATION_DATA, 2, will_property->correlation_data,
                                         will_property->correlation_data_len), fail_message(message));
        }

        if (will_property->user_property) {
            mqtt5_user_property_item_t item;
            STAILQ_FOREACH(item, will_property->user_property, next) {
                APPEND_CHECK(append_property(message, MQTT5_PROPERTY_USER_PROPERTY, 2, item->key, strlen(item->key)),
                             fail_message(message));
                APPEND_CHECK(append_property(message, 0, 2, item->value, strlen(item->value)), fail_message(message));
            }
        }

        APPEND_CHECK(update_property_len_value(message, message->length - properties_offset - 1,
                                               properties_offset), fail_message(message));
        APPEND_CHECK(append_property(message, 0, 2, info->will_topic, strlen(info->will_topic)), fail_message(message));
        APPEND_CHECK(append_property(message, 0, 2, info->will_message, info->will_length), fail_message(message));
        message->buffer[flags_offset] |= MQTT5_CONNECT_FLAG_WILL;

        if (info->will_retain) {
            message->buffer[flags_offset] |= MQTT5_CONNECT_FLAG_WILL_RETAIN;
        }

        message->buffer[flags_offset] |= (info->will_qos & 3) << 3;
    }

    if (info->username != NULL && info->username[0] != '\0') {
        APPEND_CHECK(append_property(message, 0, 2, info->username, strlen(info->username)), fail_message(message));
        message->buffer[flags_offset] |= MQTT5_CONNECT_FLAG_USERNAME;
    }

    if (info->password != NULL && info->password[0] != '\0') {
        if (info->username == NULL || info->username[0] == '\0') {
            /* In case if password is set without username, we need to set a zero length username.
             * (otherwise we violate: MQTT-3.1.2-22: If the User Name Flag is set to 0 then the Password Flag MUST be set to 0.)
             */
            APPEND_CHECK(append_property(message, 0, 2, NULL, 0), fail_message(message));
            message->buffer[flags_offset] |= MQTT5_CONNECT_FLAG_USERNAME;
        }

        APPEND_CHECK(append_property(message, 0, 2, info->password, strlen(info->password)), fail_message(message));
        message->buffer[flags_offset] |= MQTT5_CONNECT_FLAG_PASSWORD;
    }

    return fini_message(message, MQTT_MSG_TYPE_CONNECT, 0, 0, 0);
}

esp_err_t mqtt5_msg_parse_connack_property(uint8_t *buffer, size_t buffer_len, mqtt_connect_info_t *connection_info,
                                           esp_mqtt5_connection_property_storage_t *connection_property,
                                           esp_mqtt5_connection_server_resp_property_t *resp_property, int *reason_code, uint8_t *ack_flag,
                                           mqtt5_user_property_handle_t *user_property)
{
    *reason_code = 0;
    *user_property = NULL;

    if (buffer_len < 2) {
        return ESP_FAIL;
    }

    uint8_t len_bytes = 0;
    size_t offset = 1;
    size_t totlen = get_variable_len(buffer, offset, buffer_len, &len_bytes);

    if (len_bytes == 0 || totlen > SIZE_MAX - offset) {
        return ESP_FAIL;
    }

    offset += len_bytes;
    totlen += offset;

    if (totlen > buffer_len || offset + 2 > totlen) {
        ESP_LOGE(TAG, "Total length %d is over read len %d", totlen, buffer_len);
        return ESP_FAIL;
    }

    *ack_flag = buffer[offset ++]; //acknowledge flags
    *reason_code = buffer[offset ++]; //reason code
    size_t property_len = get_variable_len(buffer, offset, totlen, &len_bytes);

    if (len_bytes == 0) {
        return ESP_FAIL;
    }

    offset += len_bytes;
    uint16_t property_offset = 0, len = 0;

    if (property_len > (totlen - offset)) {
        ESP_LOGE(TAG, "Property length %d exceeds packet bounds %d", property_len, totlen - offset);
        return ESP_FAIL;
    }

    uint8_t *property = (buffer + offset);
    bool resp_info_seen = false;

    while (property_offset < property_len) {
        uint8_t property_id = property[property_offset ++];

        switch (property_id) {
        case MQTT5_PROPERTY_SESSION_EXPIRY_INTERVAL:
            if (!mqtt5_property_has_bytes(property_offset, 4, property_len)) {
                return ESP_FAIL;
            }

            MQTT5_CONVERT_ONE_BYTE_TO_FOUR(connection_property->session_expiry_interval, property[property_offset ++],
                                           property[property_offset ++], property[property_offset ++], property[property_offset ++])
            ESP_LOGD(TAG, "MQTT5_PROPERTY_SESSION_EXPIRY_INTERVAL %"PRIu32, connection_property->session_expiry_interval);
            continue;

        case MQTT5_PROPERTY_RECEIVE_MAXIMUM:
            if (!mqtt5_property_has_bytes(property_offset, 2, property_len)) {
                return ESP_FAIL;
            }

            MQTT5_CONVERT_ONE_BYTE_TO_TWO(resp_property->receive_maximum, property[property_offset ++],
                                          property[property_offset ++])
            ESP_LOGD(TAG, "MQTT5_PROPERTY_RECEIVE_MAXIMUM %d", resp_property->receive_maximum);
            continue;

        case MQTT5_PROPERTY_MAXIMUM_QOS:
            if (!mqtt5_property_has_bytes(property_offset, 1, property_len)) {
                return ESP_FAIL;
            }

            resp_property->max_qos = property[property_offset ++];
            ESP_LOGD(TAG, "MQTT5_PROPERTY_MAXIMUM_QOS %d", resp_property->max_qos);
            continue;

        case MQTT5_PROPERTY_RETAIN_AVAILABLE:
            if (!mqtt5_property_has_bytes(property_offset, 1, property_len)) {
                return ESP_FAIL;
            }

            resp_property->retain_available = property[property_offset ++];
            ESP_LOGD(TAG, "MQTT5_PROPERTY_RETAIN_AVAILABLE %d", resp_property->retain_available);
            continue;

        case MQTT5_PROPERTY_MAXIMUM_PACKET_SIZE:
            if (!mqtt5_property_has_bytes(property_offset, 4, property_len)) {
                return ESP_FAIL;
            }

            MQTT5_CONVERT_ONE_BYTE_TO_FOUR(resp_property->maximum_packet_size, property[property_offset ++],
                                           property[property_offset ++], property[property_offset ++], property[property_offset ++])
            ESP_LOGD(TAG, "MQTT5_PROPERTY_MAXIMUM_PACKET_SIZE %"PRIu32, resp_property->maximum_packet_size);
            continue;

        case MQTT5_PROPERTY_ASSIGNED_CLIENT_IDENTIFIER:
            if (!mqtt5_property_has_bytes(property_offset, 2, property_len)) {
                return ESP_FAIL;
            }

            MQTT5_CONVERT_ONE_BYTE_TO_TWO(len, property[property_offset ++], property[property_offset ++])

            if (len > MQTT5_MAX_PROPERTY_STRING_LEN || !mqtt5_property_has_bytes(property_offset, len, property_len)) {
                ESP_LOGE(TAG, "Sub-length %d exceeds property bounds", len);
                return ESP_FAIL;
            }

            if (connection_info->client_id) {
                free(connection_info->client_id);
            }

            connection_info->client_id = calloc(1, len + 1);

            if (!connection_info->client_id) {
                ESP_LOGE(TAG, "Failed to calloc %d data", len);
                return ESP_FAIL;
            }

            memcpy(connection_info->client_id, &property[property_offset], len);
            connection_info->client_id[len] = '\0';
            property_offset += len;
            ESP_LOGD(TAG, "MQTT5_PROPERTY_ASSIGNED_CLIENT_IDENTIFIER %s", connection_info->client_id);
            continue;

        case MQTT5_PROPERTY_TOPIC_ALIAS_MAXIMIM:
            if (!mqtt5_property_has_bytes(property_offset, 2, property_len)) {
                return ESP_FAIL;
            }

            MQTT5_CONVERT_ONE_BYTE_TO_TWO(resp_property->topic_alias_maximum, property[property_offset ++],
                                          property[property_offset ++])
            ESP_LOGD(TAG, "MQTT5_PROPERTY_TOPIC_ALIAS_MAXIMIM %d", resp_property->topic_alias_maximum);
            continue;

        case MQTT5_PROPERTY_REASON_STRING: //only print now
            if (!mqtt5_property_has_bytes(property_offset, 2, property_len)) {
                return ESP_FAIL;
            }

            MQTT5_CONVERT_ONE_BYTE_TO_TWO(len, property[property_offset ++], property[property_offset ++])

            if (len > MQTT5_MAX_PROPERTY_STRING_LEN || !mqtt5_property_has_bytes(property_offset, len, property_len)) {
                return ESP_FAIL;
            }

            ESP_LOGD(TAG, "MQTT5_PROPERTY_REASON_STRING %.*s", len, &property[property_offset]);
            property_offset += len;
            continue;

        case MQTT5_PROPERTY_USER_PROPERTY: {
            uint8_t *key = NULL, *value = NULL;
            size_t key_len = 0, value_len = 0;

            if (!mqtt5_property_has_bytes(property_offset, 2, property_len)) {
                return ESP_FAIL;
            }

            MQTT5_CONVERT_ONE_BYTE_TO_TWO(len, property[property_offset ++], property[property_offset ++])

            if (len > MQTT5_MAX_PROPERTY_STRING_LEN || !mqtt5_property_has_bytes(property_offset, len, property_len)) {
                return ESP_FAIL;
            }

            key = &property[property_offset];
            key_len = len;
            ESP_LOGD(TAG, "MQTT5_PROPERTY_USER_PROPERTY key: %.*s", key_len, (char *)key);
            property_offset += len;

            if (!mqtt5_property_has_bytes(property_offset, 2, property_len)) {
                return ESP_FAIL;
            }

            MQTT5_CONVERT_ONE_BYTE_TO_TWO(len, property[property_offset ++], property[property_offset ++])

            if (len > MQTT5_MAX_PROPERTY_STRING_LEN || !mqtt5_property_has_bytes(property_offset, len, property_len)) {
                return ESP_FAIL;
            }

            value = &property[property_offset];
            value_len = len;
            ESP_LOGD(TAG, "MQTT5_PROPERTY_USER_PROPERTY value: %.*s", value_len, (char *)value);
            property_offset += len;

            if (mqtt5_msg_set_user_property(user_property, (char *)key, key_len, (char *)value, value_len) != ESP_OK) {
                mqtt5_msg_delete_user_property(*user_property);
                *user_property = NULL;
                ESP_LOGE(TAG, "mqtt5_msg_set_user_property fail");
                return ESP_FAIL;
            }

            continue;
        }

        case MQTT5_PROPERTY_WILDCARD_SUBSCR_AVAILABLE:
            if (!mqtt5_property_has_bytes(property_offset, 1, property_len)) {
                return ESP_FAIL;
            }

            resp_property->wildcard_subscribe_available = property[property_offset++];
            ESP_LOGD(TAG, "MQTT5_PROPERTY_WILDCARD_SUBSCR_AVAILABLE %d", resp_property->wildcard_subscribe_available);
            continue;

        case MQTT5_PROPERTY_SUBSCR_IDENTIFIER_AVAILABLE:
            if (!mqtt5_property_has_bytes(property_offset, 1, property_len)) {
                return ESP_FAIL;
            }

            resp_property->subscribe_identifiers_available = property[property_offset++];
            ESP_LOGD(TAG, "MQTT5_PROPERTY_SUBSCR_IDENTIFIER_AVAILABLE %d", resp_property->subscribe_identifiers_available);
            continue;

        case MQTT5_PROPERTY_SHARED_SUBSCR_AVAILABLE:
            if (!mqtt5_property_has_bytes(property_offset, 1, property_len)) {
                return ESP_FAIL;
            }

            resp_property->shared_subscribe_available = property[property_offset++];
            ESP_LOGD(TAG, "MQTT5_PROPERTY_SHARED_SUBSCR_AVAILABLE %d", resp_property->shared_subscribe_available);
            continue;

        case MQTT5_PROPERTY_SERVER_KEEP_ALIVE:
            if (!mqtt5_property_has_bytes(property_offset, 2, property_len)) {
                return ESP_FAIL;
            }

            MQTT5_CONVERT_ONE_BYTE_TO_TWO(connection_info->keepalive, property[property_offset ++], property[property_offset ++])
            ESP_LOGD(TAG, "MQTT5_PROPERTY_SERVER_KEEP_ALIVE %lld", connection_info->keepalive);
            continue;

        case MQTT5_PROPERTY_RESP_INFO: {
            if (resp_info_seen) {
                return ESP_FAIL;
            }

            resp_info_seen = true;

            if (!mqtt5_property_has_bytes(property_offset, 2, property_len)) {
                return ESP_FAIL;
            }

            MQTT5_CONVERT_ONE_BYTE_TO_TWO(len, property[property_offset ++], property[property_offset ++])

            if (len > MQTT5_MAX_PROPERTY_STRING_LEN || !mqtt5_property_has_bytes(property_offset, len, property_len)) {
                return ESP_FAIL;
            }

            char *response_info = calloc(1, len + 1);

            if (!response_info) {
                ESP_LOGE(TAG, "Failed to calloc %d data", len);
                return ESP_FAIL;
            }

            memcpy(response_info, &property[property_offset], len);
            free(resp_property->response_info);
            resp_property->response_info = response_info;
            property_offset += len;
            ESP_LOGD(TAG, "MQTT5_PROPERTY_RESP_INFO %s", resp_property->response_info);
            continue;
        }

        case MQTT5_PROPERTY_SERVER_REFERENCE: //only print now
            if (!mqtt5_property_has_bytes(property_offset, 2, property_len)) {
                return ESP_FAIL;
            }

            MQTT5_CONVERT_ONE_BYTE_TO_TWO(len, property[property_offset ++], property[property_offset ++])

            if (len > MQTT5_MAX_PROPERTY_STRING_LEN || !mqtt5_property_has_bytes(property_offset, len, property_len)) {
                return ESP_FAIL;
            }

            ESP_LOGD(TAG, "MQTT5_PROPERTY_SERVER_REFERENCE %.*s", len, &property[property_offset]);
            property_offset += len;
            continue;

        case MQTT5_PROPERTY_AUTHENTICATION_METHOD: //only print now
            if (!mqtt5_property_has_bytes(property_offset, 2, property_len)) {
                return ESP_FAIL;
            }

            MQTT5_CONVERT_ONE_BYTE_TO_TWO(len, property[property_offset ++], property[property_offset ++])

            if (len > MQTT5_MAX_PROPERTY_STRING_LEN || !mqtt5_property_has_bytes(property_offset, len, property_len)) {
                return ESP_FAIL;
            }

            ESP_LOGD(TAG, "MQTT5_PROPERTY_AUTHENTICATION_METHOD %.*s", len, &property[property_offset]);
            property_offset += len;
            continue;

        case MQTT5_PROPERTY_AUTHENTICATION_DATA: //only print now
            if (!mqtt5_property_has_bytes(property_offset, 2, property_len)) {
                return ESP_FAIL;
            }

            MQTT5_CONVERT_ONE_BYTE_TO_TWO(len, property[property_offset ++], property[property_offset ++])

            if (len > MQTT5_MAX_PROPERTY_STRING_LEN || !mqtt5_property_has_bytes(property_offset, len, property_len)) {
                return ESP_FAIL;
            }

            ESP_LOGD(TAG, "MQTT5_PROPERTY_AUTHENTICATION_DATA length %d", len);
            property_offset += len;
            continue;

        default:
            ESP_LOGW(TAG, "Unknown connack property id 0x%02x", property_id);
            return ESP_FAIL;
        }
    }

    return ESP_OK;
}

static bool mqtt5_add_size(size_t *total, size_t extra)
{
    if (extra > SIZE_MAX - *total) {
        return false;
    }

    *total += extra;
    return true;
}

static bool mqtt5_add_utf8(size_t *total, size_t str_len, size_t prefix)
{
    if (str_len > UINT16_MAX || prefix > SIZE_MAX - str_len) {
        return false;
    }

    return mqtt5_add_size(total, prefix + str_len);
}

static bool mqtt5_add_user_properties(size_t *total, mqtt5_user_property_handle_t user_property)
{
    if (!user_property) {
        return true;
    }

    mqtt5_user_property_item_t item;
    STAILQ_FOREACH(item, user_property, next) {
        size_t key_len = item->key ? strlen(item->key) : 0;
        size_t value_len = item->value ? strlen(item->value) : 0;

        if (!mqtt5_add_utf8(total, key_len, 3) || !mqtt5_add_utf8(total, value_len, 2)) {
            return false;
        }
    }
    return true;
}

static bool mqtt5_add_topic_filter(size_t *total, const char *filter, bool is_share_subscribe,
                                   const char *share_name)
{
    if (!filter || filter[0] == '\0') {
        return false;
    }

    size_t filter_len = strlen(filter);

    if (is_share_subscribe) {
        if (!share_name) {
            return false;
        }

        size_t share_len = strlen(share_name);

        if (share_len > UINT16_MAX || filter_len > UINT16_MAX) {
            return false;
        }

        filter_len += share_len + sizeof("$share//") - 1;
    }

    return mqtt5_add_utf8(total, filter_len, 2);
}

/* The fixed header and the property length are reserved at their largest encodings, so the
   result is an upper bound of the encoded size, not the exact size. */
static size_t mqtt5_required_size_finish(size_t size)
{
    if (size == 0 || size > MQTT5_MAX_REMAINING_LENGTH + MQTT5_MAX_FIXED_HEADER_SIZE) {
        return 0;
    }

    return size;
}

static size_t mqtt5_msg_publish_properties_size(const esp_mqtt5_publish_property_config_t *property,
                                                const char *resp_info)
{
    /* One-byte property-length placeholder, plus room for a longer encoding. */
    size_t size = 4;

    if (!property) {
        return size;
    }

    if (property->payload_format_indicator && !mqtt5_add_size(&size, 2)) {
        return 0;
    }

    if (property->message_expiry_interval && !mqtt5_add_size(&size, 5)) {
        return 0;
    }

    if (property->topic_alias && !mqtt5_add_size(&size, 3)) {
        return 0;
    }

    if (property->response_topic) {
        size_t topic_len;

        if (resp_info && resp_info[0] != '\0') {
            size_t prefix_len = strlen(property->response_topic);
            size_t info_len = strlen(resp_info);

            if (prefix_len > SIZE_MAX - info_len || prefix_len + info_len == SIZE_MAX) {
                return 0;
            }

            topic_len = prefix_len + info_len + 1;
        } else {
            topic_len = strlen(property->response_topic);
        }

        if (!mqtt5_add_utf8(&size, topic_len, 3)) {
            return 0;
        }
    }

    if (property->correlation_data && property->correlation_data_len &&
            !mqtt5_add_utf8(&size, property->correlation_data_len, 3)) {
        return 0;
    }

    if (!mqtt5_add_user_properties(&size, property->user_property)) {
        return 0;
    }

    if (property->content_type) {
        if (!mqtt5_add_utf8(&size, strlen(property->content_type), 3)) {
            return 0;
        }
    }

    return size;
}

size_t mqtt5_msg_publish_required_size(const char *topic, size_t data_length, int qos,
                                       const esp_mqtt5_publish_property_config_t *property, const char *resp_info)
{
    bool has_topic = topic && topic[0] != '\0';

    if (!has_topic && (!property || !property->topic_alias)) {
        return 0;
    }

    size_t size = MQTT5_MAX_FIXED_HEADER_SIZE + (qos > 0 ? 2 : 0);

    if (!mqtt5_add_utf8(&size, has_topic ? strlen(topic) : 0, 2)) {
        return 0;
    }

    size_t properties = mqtt5_msg_publish_properties_size(property, resp_info);

    if (properties == 0 || !mqtt5_add_size(&size, properties) || !mqtt5_add_size(&size, data_length)) {
        return 0;
    }

    return mqtt5_required_size_finish(size);
}

size_t mqtt5_msg_subscribe_required_size(const esp_mqtt_topic_t *topic_list, int size,
                                         const esp_mqtt5_subscribe_property_config_t *property)
{
    if (!topic_list || size <= 0) {
        return 0;
    }

    /* Packet id, plus the property length reserved at its largest encoding. */
    size_t total = MQTT5_MAX_FIXED_HEADER_SIZE + 2 + 4;
    bool is_share = property && property->is_share_subscribe;
    const char *share_name = property ? property->share_name : NULL;

    if (property) {
        if (property->subscribe_id && !mqtt5_add_size(&total, 5)) {
            return 0;
        }

        if (!mqtt5_add_user_properties(&total, property->user_property)) {
            return 0;
        }
    }

    for (int topic_number = 0; topic_number < size; ++topic_number) {
        if (!mqtt5_add_topic_filter(&total, topic_list[topic_number].filter, is_share, share_name) ||
                !mqtt5_add_size(&total, 1)) {
            return 0;
        }
    }

    return mqtt5_required_size_finish(total);
}

size_t mqtt5_msg_unsubscribe_required_size(const char *topic, const esp_mqtt5_unsubscribe_property_config_t *property)
{
    size_t total = MQTT5_MAX_FIXED_HEADER_SIZE + 2 + 4;
    bool is_share = property && property->is_share_subscribe;

    if (property && !mqtt5_add_user_properties(&total, property->user_property)) {
        return 0;
    }

    if (!mqtt5_add_topic_filter(&total, topic, is_share, property ? property->share_name : NULL)) {
        return 0;
    }

    return mqtt5_required_size_finish(total);
}

mqtt_message_t *mqtt5_msg_publish(mqtt_message_t *message, const char *topic, const char *data, int data_length,
                                  int qos, int retain, uint16_t message_id, const esp_mqtt5_publish_property_config_t *property, const char *resp_info)
{
    init_message(message);

    if ((topic == NULL || topic[0] == '\0') && (!property || !property->topic_alias)) {
        ESP_LOGE(TAG, "Message must have a topic filter or a topic alias set");
        return fail_message(message);
    }

    int topic_len = (topic == NULL || topic[0] == '\0') ? 0 : strlen(topic);
    APPEND_CHECK(append_property(message, 0, 2, topic, topic_len), fail_message(message));

    if (data == NULL && data_length > 0) {
        return fail_message(message);
    }

    if (qos > 0) {
        if (append_message_id(message, message_id) == 0) {
            return fail_message(message);
        }
    }

    int properties_offset = message->length;
    message->length ++;

    if (property) {
        if (property->payload_format_indicator) {
            APPEND_CHECK(append_property(message, MQTT5_PROPERTY_PAYLOAD_FORMAT_INDICATOR, 1, NULL, 1),
                         fail_message(message));
        }

        if (property->message_expiry_interval) {
            APPEND_CHECK(append_property(message, MQTT5_PROPERTY_MESSAGE_EXPIRY_INTERVAL, 4, NULL,
                                         property->message_expiry_interval), fail_message(message));
        }

        if (property->topic_alias) {
            APPEND_CHECK(append_property(message, MQTT5_PROPERTY_TOPIC_ALIAS, 2, NULL, property->topic_alias),
                         fail_message(message));
        }

        if (property->response_topic) {
            if (resp_info && strlen(resp_info)) {
                const char *const parts[] = {property->response_topic, "/", resp_info};
                APPEND_CHECK(append_joined_string(message, MQTT5_PROPERTY_RESPONSE_TOPIC, parts, 3),
                             fail_message(message));
            } else {
                APPEND_CHECK(append_property(message, MQTT5_PROPERTY_RESPONSE_TOPIC, 2, property->response_topic,
                                             strlen(property->response_topic)), fail_message(message));
            }
        }

        if (property->correlation_data && property->correlation_data_len) {
            APPEND_CHECK(append_property(message, MQTT5_PROPERTY_CORRELATION_DATA, 2, property->correlation_data,
                                         property->correlation_data_len), fail_message(message));
        }

        if (property->user_property) {
            mqtt5_user_property_item_t item;
            STAILQ_FOREACH(item, property->user_property, next) {
                APPEND_CHECK(append_property(message, MQTT5_PROPERTY_USER_PROPERTY, 2, item->key, strlen(item->key)),
                             fail_message(message));
                APPEND_CHECK(append_property(message, 0, 2, item->value, strlen(item->value)), fail_message(message));
            }
        }

        if (property->content_type) {
            APPEND_CHECK(append_property(message, MQTT5_PROPERTY_CONTENT_TYPE, 2, property->content_type,
                                         strlen(property->content_type)), fail_message(message));
        }
    }

    APPEND_CHECK(update_property_len_value(message, message->length - properties_offset - 1,
                                           properties_offset), fail_message(message));

    if (message->length + data_length > message->buffer_length) {
        // Not enough size in buffer -> fragment this message
        message->fragmented_msg_data_offset = message->length;
        memcpy(message->buffer + message->length, data,
               message->buffer_length - message->length);
        message->length = message->buffer_length;
        message->fragmented_msg_total_length = data_length +
                                               message->fragmented_msg_data_offset;
    } else {
        if (data != NULL) {
            memcpy(message->buffer + message->length, data, data_length);
            message->length += data_length;
        }

        message->fragmented_msg_total_length = 0;
    }

    return fini_message(message, MQTT_MSG_TYPE_PUBLISH, 0, qos, retain);
}

int mqtt5_msg_get_reason_code(uint8_t *buffer, size_t length)
{
    if (length < 2) {
        return -1;
    }

    uint8_t len_bytes = 0;
    size_t offset = 1; // Message type
    size_t variable_len = get_variable_len(buffer, offset, length, &len_bytes);

    if (len_bytes == 0 || variable_len > length - 1 - len_bytes) {
        return -1;
    }

    offset += len_bytes;
    size_t packet_end = offset + variable_len;
    uint8_t type = mqtt5_get_type(buffer);

    switch (type) {
    case MQTT_MSG_TYPE_PUBACK:
    case MQTT_MSG_TYPE_PUBREC:
    case MQTT_MSG_TYPE_PUBREL:
    case MQTT_MSG_TYPE_PUBCOMP:
        if (variable_len == 2) {
            return 0;
        }

        offset += 2; //skip the message id

        if (offset >= packet_end) {
            ESP_LOGE(TAG, "Invalid control packet type %d, reason code is absent", type);
            return -1;
        }

        return buffer[offset];

    case MQTT_MSG_TYPE_SUBACK:
    case MQTT_MSG_TYPE_UNSUBACK: {
        if (offset + 2 >= packet_end) {
            return -1;
        }

        offset += 2; //skip the message id

        if (offset >= packet_end) {
            return -1;
        }

        size_t property_len = get_variable_len(buffer, offset, packet_end, &len_bytes);

        if (len_bytes == 0 || property_len > packet_end - offset - len_bytes) {
            return -1;
        }

        offset = offset + len_bytes + property_len;

        if (offset >= packet_end) {
            ESP_LOGE(TAG, "Invalid control packet type %d, reason code is absent", type);
            return -1;
        }

        return buffer[offset];
    }

    case MQTT_MSG_TYPE_DISCONNECT:
        if (offset >= packet_end) {
            return -1;
        } else {
            return buffer[offset];
        }

    default:
        break;
    }

    return -1;
}

mqtt_message_t *mqtt5_msg_subscribe(mqtt_message_t *message, const esp_mqtt_topic_t *topic_list, int size,
                                    uint16_t message_id, const esp_mqtt5_subscribe_property_config_t *property)
{
    init_message(message);

    if (append_message_id(message, message_id) == 0) {
        return fail_message(message);
    }

    int properties_offset = message->length;
    message->length ++;

    if (property) {
        if (property->subscribe_id) {
            APPEND_CHECK(append_property(message, MQTT5_PROPERTY_SUBSCRIBE_IDENTIFIER, 0, NULL, property->subscribe_id),
                         fail_message(message));
        }

        if (property->user_property) {
            mqtt5_user_property_item_t item;
            STAILQ_FOREACH(item, property->user_property, next) {
                APPEND_CHECK(append_property(message, MQTT5_PROPERTY_USER_PROPERTY, 2, item->key, strlen(item->key)),
                             fail_message(message));
                APPEND_CHECK(append_property(message, 0, 2, item->value, strlen(item->value)), fail_message(message));
            }
        }
    }

    APPEND_CHECK(update_property_len_value(message, message->length - properties_offset - 1,
                                           properties_offset), fail_message(message));

    for (int topic_number = 0; topic_number < size; ++topic_number) {
        if (topic_list[topic_number].filter[0] == '\0') {
            return fail_message(message);
        }

        if (property && property->is_share_subscribe) {
            if (!property->share_name) {
                return fail_message(message);
            }

            const char *const parts[] = {MQTT5_SHARED_SUB_PREFIX, property->share_name, "/",
                                         topic_list[topic_number].filter
                                        };
            APPEND_CHECK(append_joined_string(message, 0, parts, 4), fail_message(message));
        } else {
            APPEND_CHECK(append_property(message, 0, 2, topic_list[topic_number].filter,
                                         strlen(topic_list[topic_number].filter)), fail_message(message));
        }

        if (message->length + 1 > message->buffer_length) {
            return fail_message(message);
        }

        message->buffer[message->length] = 0;

        if (property) {
            if (property->retain_handle > 0 && property->retain_handle < 3) {
                message->buffer[message->length] |= (property->retain_handle & 3) << 4;
            }

            if (property->no_local_flag) {
                message->buffer[message->length] |= (property->no_local_flag << 2);
            }

            if (property->retain_as_published_flag) {
                message->buffer[message->length] |= (property->retain_as_published_flag << 3);
            }
        }

        message->buffer[message->length] |= (topic_list[topic_number].qos & 3);
        message->length ++;
    }

    return fini_message(message, MQTT_MSG_TYPE_SUBSCRIBE, 0, 1, 0);
}

mqtt_message_t *mqtt5_msg_disconnect(mqtt_message_t *message,
                                     esp_mqtt5_disconnect_property_config_t *disconnect_property_info)
{
    init_message(message);
    int reason_offset = message->length;
    message->buffer[message->length ++] = 0;
    int properties_offset = message->length;
    message->length ++;

    if (disconnect_property_info) {
        if (disconnect_property_info->session_expiry_interval) {
            APPEND_CHECK(append_property(message, MQTT5_PROPERTY_SESSION_EXPIRY_INTERVAL, 4, NULL,
                                         disconnect_property_info->session_expiry_interval), fail_message(message));
        }

        if (disconnect_property_info->user_property) {
            mqtt5_user_property_item_t item;
            STAILQ_FOREACH(item, disconnect_property_info->user_property, next) {
                APPEND_CHECK(append_property(message, MQTT5_PROPERTY_USER_PROPERTY, 2, item->key, strlen(item->key)),
                             fail_message(message));
                APPEND_CHECK(append_property(message, 0, 2, item->value, strlen(item->value)), fail_message(message));
            }
        }

        if (disconnect_property_info->disconnect_reason) {
            message->buffer[reason_offset] = disconnect_property_info->disconnect_reason;
        }
    }

    APPEND_CHECK(update_property_len_value(message, message->length - properties_offset - 1,
                                           properties_offset), fail_message(message));
    return fini_message(message, MQTT_MSG_TYPE_DISCONNECT, 0, 0, 0);
}

mqtt_message_t *mqtt5_msg_unsubscribe(mqtt_message_t *message, const char *topic, uint16_t message_id,
                                      const esp_mqtt5_unsubscribe_property_config_t *property)
{
    init_message(message);

    if (topic == NULL || topic[0] == '\0') {
        return fail_message(message);
    }

    if (append_message_id(message, message_id) == 0) {
        return fail_message(message);
    }

    int properties_offset = message->length;
    message->length ++;

    if (property) {
        if (property->user_property) {
            mqtt5_user_property_item_t item;
            STAILQ_FOREACH(item, property->user_property, next) {
                APPEND_CHECK(append_property(message, MQTT5_PROPERTY_USER_PROPERTY, 2, item->key, strlen(item->key)),
                             fail_message(message));
                APPEND_CHECK(append_property(message, 0, 2, item->value, strlen(item->value)), fail_message(message));
            }
        }
    }

    APPEND_CHECK(update_property_len_value(message, message->length - properties_offset - 1,
                                           properties_offset), fail_message(message));

    if (property && property->is_share_subscribe) {
        if (!property->share_name) {
            return fail_message(message);
        }

        const char *const parts[] = {MQTT5_SHARED_SUB_PREFIX, property->share_name, "/", topic};
        APPEND_CHECK(append_joined_string(message, 0, parts, 4), fail_message(message));
    } else {
        APPEND_CHECK(append_property(message, 0, 2, topic, strlen(topic)), fail_message(message));
    }

    return fini_message(message, MQTT_MSG_TYPE_UNSUBSCRIBE, 0, 1, 0);
}

mqtt_message_t *mqtt5_msg_puback(mqtt_message_t *message, uint16_t message_id)
{
    init_message(message);

    if (append_message_id(message, message_id) == 0) {
        return fail_message(message);
    }

    message->buffer[message->length ++] = 0; // Regard it is success
    int properties_offset = message->length;
    message->length ++;
    APPEND_CHECK(update_property_len_value(message, message->length - properties_offset - 1,
                                           properties_offset), fail_message(message));
    return fini_message(message, MQTT_MSG_TYPE_PUBACK, 0, 0, 0);
}

mqtt_message_t *mqtt5_msg_pubrec(mqtt_message_t *message, uint16_t message_id)
{
    init_message(message);

    if (append_message_id(message, message_id) == 0) {
        return fail_message(message);
    }

    message->buffer[message->length ++] = 0; // Regard it is success
    int properties_offset = message->length;
    message->length ++;
    APPEND_CHECK(update_property_len_value(message, message->length - properties_offset - 1,
                                           properties_offset), fail_message(message));
    return fini_message(message, MQTT_MSG_TYPE_PUBREC, 0, 0, 0);
}

mqtt_message_t *mqtt5_msg_pubrel(mqtt_message_t *message, uint16_t message_id)
{
    init_message(message);

    if (append_message_id(message, message_id) == 0) {
        return fail_message(message);
    }

    message->buffer[message->length ++] = 0; // Regard it is success
    int properties_offset = message->length;
    message->length ++;
    APPEND_CHECK(update_property_len_value(message, message->length - properties_offset - 1,
                                           properties_offset), fail_message(message));
    return fini_message(message, MQTT_MSG_TYPE_PUBREL, 0, 1, 0);
}

mqtt_message_t *mqtt5_msg_pubcomp(mqtt_message_t *message, uint16_t message_id)
{
    init_message(message);

    if (append_message_id(message, message_id) == 0) {
        return fail_message(message);
    }

    message->buffer[message->length ++] = 0; // Regard it is success
    int properties_offset = message->length;
    message->length ++;
    APPEND_CHECK(update_property_len_value(message, message->length - properties_offset - 1,
                                           properties_offset), fail_message(message));
    return fini_message(message, MQTT_MSG_TYPE_PUBCOMP, 0, 0, 0);
}

void mqtt5_msg_delete_user_property(mqtt5_user_property_handle_t user_property_list)
{
    if (user_property_list) {
        mqtt5_user_property_item_t item;
        mqtt5_user_property_item_t tmp;
        STAILQ_FOREACH_SAFE(item, user_property_list, next, tmp) {
            STAILQ_REMOVE(user_property_list, item, mqtt5_user_property, next);
            free(item->key);
            free(item->value);
            free(item);
        }
    }

    free(user_property_list);
}

mqtt5_user_property_handle_t mqtt5_msg_create_user_property_list(void)
{
    mqtt5_user_property_handle_t user_property = calloc(1, sizeof(struct mqtt5_user_property_list_t));
    ESP_MEM_CHECK(TAG, user_property, return NULL);
    STAILQ_INIT(user_property);
    return user_property;
}

uint8_t mqtt5_msg_get_user_property_count(mqtt5_user_property_handle_t user_property_list)
{
    uint8_t count = 0;
    mqtt5_user_property_item_t item;
    STAILQ_FOREACH(item, user_property_list, next) {
        count ++;
    }
    return count;
}

static void mqtt5_msg_free_user_property_result(esp_mqtt5_user_property_item_t *item)
{
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wcast-qual"
    free((void *)item->key);
    free((void *)item->value);
#pragma GCC diagnostic pop
    item->key = NULL;
    item->value = NULL;
}

esp_err_t mqtt5_msg_get_user_property(mqtt5_user_property_handle_t user_property_list,
                                      esp_mqtt5_user_property_item_t *item, uint8_t *item_num)
{
    int property_item_idx = 0;
    int j = 0;
    mqtt5_user_property_item_t user_property_item;
    uint8_t num = *item_num;
    STAILQ_FOREACH(user_property_item, user_property_list, next) {
        if (property_item_idx < num) {
            size_t item_key_len = strlen(user_property_item->key);
            size_t item_value_len = strlen(user_property_item->value);
            char *key = calloc(1, item_key_len + 1);
            ESP_MEM_CHECK(TAG, key, goto err);
            memcpy(key, user_property_item->key, item_key_len);
            key[item_key_len] = '\0';
            char *value = calloc(1, item_value_len + 1);
            ESP_MEM_CHECK(TAG, value, {
                free(key);
                goto err;
            });
            memcpy(value, user_property_item->value, item_value_len);
            value[item_value_len] = '\0';
            item[property_item_idx].key = key;
            item[property_item_idx].value = value;
            property_item_idx ++;
        } else {
            break;
        }
    }
    *item_num = property_item_idx;
    return ESP_OK;
err:

    for (j = 0; j < property_item_idx; j ++) {
        mqtt5_msg_free_user_property_result(&item[j]);
    }

    return ESP_ERR_NO_MEM;
}

esp_err_t mqtt5_msg_copy_user_property(mqtt5_user_property_handle_t user_property_new,
                                       const struct mqtt5_user_property_list_t *user_property_old)
{
    mqtt5_user_property_item_t old_item;
    mqtt5_user_property_item_t new_item;
    STAILQ_FOREACH(old_item, user_property_old, next) {
        new_item = calloc(1, sizeof(mqtt5_user_property_t));
        ESP_MEM_CHECK(TAG, new_item, return ESP_FAIL);
        new_item->key = strdup(old_item->key);
        ESP_MEM_CHECK(TAG, new_item->key, {
            free(new_item);
            return ESP_FAIL;
        });
        new_item->value = strdup(old_item->value);
        ESP_MEM_CHECK(TAG, new_item->value, {
            free(new_item->key);
            free(new_item);
            return ESP_FAIL;
        });
        STAILQ_INSERT_TAIL(user_property_new, new_item, next);
    }
    return ESP_OK;
}
