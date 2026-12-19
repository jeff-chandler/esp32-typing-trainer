# Talkie (ArminJo), vendored from https://github.com/ArminJo/Talkie
# Only the ESP32-relevant sources are compiled; vocab files are data.
# PATCHED (unverified on hardware): src/Talkie.cpp DAC_PIN 25 -> 26,
# because the CYD speaker amp is on GPIO26, not GPIO25. See README.
file(GLOB SRCS "src/Talkie.cpp" "src/TalkieUlils.cpp"
               "src/Vocab_US_TI99.cpp" "src/Vocab_Special.cpp")
idf_component_register(SRCS ${SRCS}
                       INCLUDE_DIRS "src"
                       REQUIRES arduino-esp32)
