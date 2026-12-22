idf_component_register(SRCS "test_mqtt5.cpp" "test_mqtt5_client_broker.cpp" "test_mqtt5_client_concurrency.cpp"
                    PRIV_REQUIRES mqtt common
                    WHOLE_ARCHIVE TRUE)
