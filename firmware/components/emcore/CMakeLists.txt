# The shared core (map rendering, search, routing, guidance) from ../../../core.
set(CORE ${CMAKE_CURRENT_LIST_DIR}/../../../core)
file(GLOB SRCS ${CORE}/src/*.c)
idf_component_register(SRCS ${SRCS}
                       INCLUDE_DIRS ${CORE}/include ${CORE}/third_party
                       REQUIRES pthread)
target_compile_options(${COMPONENT_LIB} PRIVATE -O2 -Wno-unused-function -Wno-format-truncation -Wno-unused-variable)
