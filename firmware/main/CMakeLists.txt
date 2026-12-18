set(APP ${CMAKE_CURRENT_LIST_DIR}/../../app)
set(FONTS ${CMAKE_CURRENT_LIST_DIR}/../../assets/fonts)
idf_component_register(SRCS main.c gps.c ${APP}/app.c ${APP}/ui.c
                       INCLUDE_DIRS . ${APP}
                       REQUIRES emcore esp_driver_uart esp_driver_sdmmc fatfs sdmmc esp_timer pthread
                       EMBED_FILES ${FONTS}/Roboto-Regular.ttf ${FONTS}/Roboto-Medium.ttf ${FONTS}/Roboto-Bold.ttf
                                   ${FONTS}/Roboto-Italic.ttf ${FONTS}/MaterialIcons-Regular.ttf)
target_compile_options(${COMPONENT_LIB} PRIVATE -O2 -Wno-format-truncation -Wno-unused-function)
