set(MF_DIR ${CMAKE_CURRENT_LIST_DIR}/microfrontend)

set(MF_SRCS
    ${MF_DIR}/frontend.c
    ${MF_DIR}/frontend_util.c
    ${MF_DIR}/filterbank.c
    ${MF_DIR}/filterbank_util.c
    ${MF_DIR}/fft.cc
    ${MF_DIR}/fft_util.cc
    ${MF_DIR}/window.c
    ${MF_DIR}/window_util.c
    ${MF_DIR}/log_lut.c
    ${MF_DIR}/log_scale.c
    ${MF_DIR}/log_scale_util.c
    ${MF_DIR}/noise_reduction.c
    ${MF_DIR}/noise_reduction_util.c
    ${MF_DIR}/pcan_gain_control.c
    ${MF_DIR}/pcan_gain_control_util.c
    ${MF_DIR}/tools/kiss_fft.c
    ${MF_DIR}/tools/kiss_fftr.c
)

set(WAKE_DIR "${CMAKE_CURRENT_LIST_DIR}/../../../../wakeword_model")

idf_component_register(
    SRCS
        "streaming_model.cpp"
        "wake_engine.cpp"
        ${MF_SRCS}
    INCLUDE_DIRS
        "include"
        ${MF_DIR}
        "shim"
    EMBED_FILES
        ${WAKE_DIR}/stream_state_internal_quant.tflite
        ${WAKE_DIR}/stream_state_internal_quant.json
    REQUIRES
        espressif__esp-tflite-micro
        json
        freertos
        esp_timer
)

target_compile_options(${COMPONENT_LIB} PRIVATE -Wno-unused-parameter -Wno-maybe-uninitialized)
target_include_directories(${COMPONENT_LIB} PRIVATE ${MF_DIR}/tools)
target_compile_definitions(${COMPONENT_LIB} PRIVATE FIXED_POINT=16)
