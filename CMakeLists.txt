cmake_minimum_required(VERSION 3.7)
project(Filters)

include(filters.cmake)

add_definitions(-fpic)

SET(LIBBCG729_SRC
        ${CMAKE_CURRENT_SOURCE_DIR}/dec_g729.c
)

# libbcg729.a as build_thirdparties.sh builds it: every bcg729 source, of
# which the link keeps the decoder only.
SET(LIBBCG729_LIBS
        ${CMAKE_CURRENT_SOURCE_DIR}/lib/libbcg729.a
)

SET(LIBBCG729_INC
        ${CMAKE_CURRENT_SOURCE_DIR}/include
        ${CMAKE_CURRENT_SOURCE_DIR}/include/bcg729
)

add_filter(libbcg729
        "${LIBBCG729_SRC}"
        "${LIBBCG729_LIBS}"
        []
        ""
        "${LIBBCG729_INC}"
        ""
        "1")
