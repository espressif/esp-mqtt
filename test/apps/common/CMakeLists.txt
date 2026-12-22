idf_component_register(SRCS test_mqtt_local_broker.cpp test_mqtt_catch2_main.cpp test_mqtt_enqueue_publish.cpp
                    INCLUDE_DIRS ${CMAKE_CURRENT_LIST_DIR}/include
                    LDFRAGMENTS linker.lf
                    REQUIRES espressif__catch2 mqtt esp_event esp_hw_support freertos heap pthread
                    PRIV_REQUIRES esp_netif esp_system log lwip espressif__mosquitto)
