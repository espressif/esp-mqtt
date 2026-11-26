
idf_component_register(SRCS test_mqtt_local_broker.c
                    INCLUDE_DIRS ${CMAKE_CURRENT_LIST_DIR}/include
                    PRIV_REQUIRES unity lwip espressif__mosquitto)
