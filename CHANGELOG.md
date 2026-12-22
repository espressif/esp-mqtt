# Changelog

## [1.2.1](https://github.com/espressif/esp-mqtt/compare/v1.2.0...v1.2.1) (2026-12-22)


### Bug Fixes

* **mqtt5:** Use 32-bit value for subscription identifier ([a15514a](https://github.com/espressif/esp-mqtt/commit/a15514ada5fc2935994430f1a64e8c9223e9a64a))

## [1.2.0](https://github.com/espressif/esp-mqtt/compare/v1.1.0...v1.2.0) (2026-12-14)


### Features

* Adds a state to reported states to differentiate init ([078081e](https://github.com/espressif/esp-mqtt/commit/078081edcc2613c46f2e5d36beb1699db6c7f9aa)), closes [#307](https://github.com/espressif/esp-mqtt/issues/307)
* Adds an event reporting PING related control messages ([7e52c2e](https://github.com/espressif/esp-mqtt/commit/7e52c2eba1fa8d364402bce20f9b823da533edc6)), closes [#334](https://github.com/espressif/esp-mqtt/issues/334)


### Bug Fixes

* Avoid double-free on duplicated connack response info ([aa448e4](https://github.com/espressif/esp-mqtt/commit/aa448e4a5a31d4a3d8cda314790acbd7871ed5d3))
* Avoid keep the client locked in reconnection if stop is requested ([c29cdda](https://github.com/espressif/esp-mqtt/commit/c29cdda15f2812207a5740e7ec8f6efdd59d8e77))
* Correct outbox limit tracking to use the buffer length and not message ([2ee53b9](https://github.com/espressif/esp-mqtt/commit/2ee53b9266d0c1af1d18c561272bdd34903e033d))
* Examples to use available mosquitto broker ([6694e60](https://github.com/espressif/esp-mqtt/commit/6694e60134ccffc3e36599c4468373140af455aa))
* Make the keepalive data static ([2f5ccb5](https://github.com/espressif/esp-mqtt/commit/2f5ccb575c6e1b72c9a0262cdd4215fc54dcce84))
* **mqtt_utils:** Include stdint.h for intptr_t ([b78aeb3](https://github.com/espressif/esp-mqtt/commit/b78aeb33dfd0405808293eeb35ee12aacef66f8e))
* **mqtt5:** Bound packet identifier parsing ([bad208b](https://github.com/espressif/esp-mqtt/commit/bad208b15ad425bf8d6e733b5c1afb78e5cbd9c9))
* **mqtt5:** Bound publish property parsing ([6495b1c](https://github.com/espressif/esp-mqtt/commit/6495b1c0a8ec102f588c2040163175d3049f71f3))
* **mqtt5:** Encode joined subscription topics ([f328fee](https://github.com/espressif/esp-mqtt/commit/f328feea955fd5efd50cbe44639d7be124e23600))
* **mqtt5:** Prevent OOB read from mqtt 5 property ([bfa16b9](https://github.com/espressif/esp-mqtt/commit/bfa16b9236f44443dba7b46e834a477d380ec759))
* **mqtt5:** Reject truncated variable byte integers ([701f6d1](https://github.com/espressif/esp-mqtt/commit/701f6d1397bda263de65bcd0592d9e0edfb42406))
* **mqtt5:** Respect packet end for reason codes ([2a59a03](https://github.com/espressif/esp-mqtt/commit/2a59a03e7adbb236c9d54ed6f27b3b5c515f06cc))
* **mqtt5:** Validate CONNACK packet bounds ([8e681bf](https://github.com/espressif/esp-mqtt/commit/8e681bf131e9cda021097e45b3326dfa093a120c))
* **mqtt5:** Validate PUBACK parser bounds ([3b20035](https://github.com/espressif/esp-mqtt/commit/3b20035703f85cc92ee98f7077cdac5c8c616fa4))
* **mqtt5:** Validate SUBACK parser bounds ([5c13c0f](https://github.com/espressif/esp-mqtt/commit/5c13c0f1bed0303aab2a4219b3e2ed2c910b2c6d))
* Out of bounds read in connack parsing ([8fffa65](https://github.com/espressif/esp-mqtt/commit/8fffa656cee30b5d0a734df65cd422b9fb246b53))
* Prevent overwriting properties from multiple tasks ([e21ebb3](https://github.com/espressif/esp-mqtt/commit/e21ebb3e8d284106bd82747e29f893a843155b96))
* Reduce locking on enqueue by introducing a separated outbox lock ([6b46aa1](https://github.com/espressif/esp-mqtt/commit/6b46aa1bcd21efcde9b0e5e1404fd8e228145cf6)), closes [#231](https://github.com/espressif/esp-mqtt/issues/231)
* Rejects NULL properties in the mqtt5 functions ([6ccf20d](https://github.com/espressif/esp-mqtt/commit/6ccf20d40e6e9e8ebe3eb519bb68425e4c808efb))
* Small getter bug for empty paylods ([22d69fe](https://github.com/espressif/esp-mqtt/commit/22d69feaea41adfa99b069f2233757f7cf1fd2b7))


### Documentation

* Fix documentation formatting to improve reading ([5dc88a6](https://github.com/espressif/esp-mqtt/commit/5dc88a64920205fe148f6fcb0d2d61ca751b3c6e)), closes [#336](https://github.com/espressif/esp-mqtt/issues/336)

## [1.1.0](https://github.com/espressif/esp-mqtt/compare/v1.0.0...v1.1.0) (2026-07-30)


### Features

* Add support for percent-encoding in password and it's corresponding test ([32df7e2](https://github.com/espressif/esp-mqtt/commit/32df7e27fc2497ae38eb76f2aafef83ecebce310))
* Adds support to use PSA opaque DS driver ([11f070c](https://github.com/espressif/esp-mqtt/commit/11f070c685d98d026d4975695daa788498318357))
* Allows esp-mqtt task and work buffers to be allocated in external memory ([b21e6bb](https://github.com/espressif/esp-mqtt/commit/b21e6bb3d4129ea61077a51ce7423579be46c7f3))
* **mqtt5:** Exposes server properties in connect event ([e121e1b](https://github.com/espressif/esp-mqtt/commit/e121e1b34b9dfab7eec7b8014576d8672e8f0e31)), closes [#325](https://github.com/espressif/esp-mqtt/issues/325)
* **mqtt:** Add API to get MQTT client's status ([b6e8c65](https://github.com/espressif/esp-mqtt/commit/b6e8c65305dae8544f1c59b11e7cdaad7aa0730d))
* **mqtt:** Conformance test infrastructure (DUT app + CI) ([3f62c75](https://github.com/espressif/esp-mqtt/commit/3f62c7578160a0a398ab6959c3048559df68c958))
* Provide reason code in MQTT event ([f1fc00c](https://github.com/espressif/esp-mqtt/commit/f1fc00ca4436ad9b7e786dc0c1d63d382bf78e61))


### Bug Fixes

* Change CI Images from gitlab to Docker ([e5cf3d2](https://github.com/espressif/esp-mqtt/commit/e5cf3d25549bd92dd6ae357d4b7e98c74b7f4f42))
* **examples:** Add nvs_flash dependency explicitly ([d289d73](https://github.com/espressif/esp-mqtt/commit/d289d73fc635de6b6f7f45cc0359c1675c11ff0b))
* Fixed uri inconsistency when updated ([736d440](https://github.com/espressif/esp-mqtt/commit/736d4403616da2f99377c1747429e231aea8ffb0))
* Mqtt examples default broker ([6cf94c4](https://github.com/espressif/esp-mqtt/commit/6cf94c4011cbcd6711dd8c7e7e40b53259291027))
* **mqtt_msg:** Fix signed integer overflow in remaining length decoding ([689a265](https://github.com/espressif/esp-mqtt/commit/689a2656a76f10466c58c1278498eca2eff38925))
* **mqtt5:** Fix mqtt5 max inflight message counting ([20b6eb0](https://github.com/espressif/esp-mqtt/commit/20b6eb0e30376703df70c3fb87e20a5e0e80cdd9)), closes [#312](https://github.com/espressif/esp-mqtt/issues/312)
* **mqtt5:** Fix UB in variable len processing ([a5695b0](https://github.com/espressif/esp-mqtt/commit/a5695b05f378a26edfecfe821fbcbd0e314672b4))
* **mqtt5:** Remove in_buffer_length constraint on maximum_packet_size ([08f0d26](https://github.com/espressif/esp-mqtt/commit/08f0d26bb3ac6b8343b54df17b46eddc5c240f38))
* **mqtt5:** Removes incorrect reason code verification when resending pubrel ([3fdfc06](https://github.com/espressif/esp-mqtt/commit/3fdfc0617e404ac3df795cf1bbea9c23180aa120)), closes [#333](https://github.com/espressif/esp-mqtt/issues/333)
* **mqtt5:** Sanitize property len/types to harden mqtt5-msg ([6f15500](https://github.com/espressif/esp-mqtt/commit/6f155005df004a25bff1323dfec29e03632998d4))
* **mqtt:** Fix unused-but-set-variable warning ([3a15be4](https://github.com/espressif/esp-mqtt/commit/3a15be48079e82bd167a93e283c51341271a3462))
* Prevent control messages to be counted in mqtt5 ([cf77940](https://github.com/espressif/esp-mqtt/commit/cf779408ebd4e4e792a3df86c21402c9346f5830))
* Removes forward / from topics in examples and test ([55ee628](https://github.com/espressif/esp-mqtt/commit/55ee628c30b71f0a1283db3a718ea3bc7f2a0e47))
* Update images from Docker to Gitlab container ([9198843](https://github.com/espressif/esp-mqtt/commit/91988439b553ba749d213a6c8efaa7ae514b93d6))


### Documentation

* Add advice regarding outbox message pile-up to the documentation ([0069d74](https://github.com/espressif/esp-mqtt/commit/0069d74433be617656b191ad4cde407501f472b8))
* Clarify defaults on configuration options ([4c0edaf](https://github.com/espressif/esp-mqtt/commit/4c0edaf09af59d8e32cb2581e233c4b87509a6d6))
* Clarify that esp_mqtt_client_reconnect behaviour ([c4ca04f](https://github.com/espressif/esp-mqtt/commit/c4ca04f88c903aead6dacf291b1b6851d2cf25e6))
* Clarify when MQTT_EVENT_DISCONNECTED and MQTT_EVENT_ERROR are dispatched ([a84ecb3](https://github.com/espressif/esp-mqtt/commit/a84ecb365306c6a772729776fc537d7cb22b2847))
* Fix documentation link ([367a469](https://github.com/espressif/esp-mqtt/commit/367a469911d1cd808cca41fb84a875c9f54b100b))
* **mqtt:** Clarify outbox limit (bytes) vs buffer.out_size; add sizing guidance ([b2df2e4](https://github.com/espressif/esp-mqtt/commit/b2df2e4f72fd61622a8952398219cea30f853ee9))
* Re-enable zh_CN build ([4cfd15f](https://github.com/espressif/esp-mqtt/commit/4cfd15f0a918701c23c81be1a9829be845f09f81))
