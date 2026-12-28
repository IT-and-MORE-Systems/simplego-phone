# The pictures of the Store's App pages (p4.cmake collects them in
# P4_PICTURE_FILES): on a board with a "pictures" partition as many of them as
# fit go into one file for it (tools/gen_pictures_partition.py), the rest stays
# in the program, as all of them do on a board without it. "idf.py flash" writes
# the file together with the program (main/CMakeLists.txt).
# SPDX-License-Identifier: AGPL-3.0

set(_dir "${CMAKE_CURRENT_BINARY_DIR}/pictures")
set(_tool "${P4_COMMON}/../../tools/gen_pictures_partition.py")
get_filename_component(_tool "${_tool}" ABSOLUTE)

partition_table_get_partition_info(_cap "--partition-name pictures" "size")
if(NOT _cap)
    set(_cap 0)
endif()

idf_build_get_property(_python PYTHON)
execute_process(COMMAND ${_python} "${_tool}" --capacity ${_cap} --out-dir "${_dir}" ${P4_PICTURE_FILES}
                RESULT_VARIABLE _rc)
if(NOT _rc EQUAL 0)
    message(FATAL_ERROR "The pictures of the App pages could not be packed")
endif()
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${_tool}" ${P4_PICTURE_FILES})

include("${_dir}/pictures_embed.cmake")
list(APPEND DEVICE_EMBED_FILES ${P4_PICTURES_EMBED})
list(APPEND DEVICE_INCLUDE_DIRS "${_dir}")
set(P4_PICTURES_BIN "")
if(EXISTS "${_dir}/pictures.bin")
    set(P4_PICTURES_BIN "${_dir}/pictures.bin")
endif()
