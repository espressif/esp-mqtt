idf_component_register(SRCS "test_mqtt.cpp" "test_mqtt_client_broker.cpp"
                    PRIV_REQUIRES mqtt common
                    WHOLE_ARCHIVE TRUE)
