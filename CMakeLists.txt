cmake_minimum_required(VERSION 3.16)
project(fastdl VERSION 1.0.0 LANGUAGES CXX)

find_package(Threads REQUIRED)

add_library(fastdl SHARED)

target_sources(fastdl PRIVATE
	src/Base.hpp
	src/Main.cpp)

# This project is intended to be built as plugins/fastdlserver inside the
# CoD4x_Server tree, so keep ".." for CoD4X plugin headers.
target_include_directories(fastdl PUBLIC
	src
	..)

set_target_properties(fastdl PROPERTIES
	PREFIX ""
	OUTPUT_NAME fastdl
	LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}"
	RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}")

if(NOT WIN32)
	# CoD4X Linux server/plugins are 32-bit. Do not strip: CoD4X loader reads
	# the plugin string/symbol information before calling OnInit().
	target_compile_options(fastdl PRIVATE -m32 -fvisibility=hidden -mtune=core2 -g)
	target_link_options(fastdl PRIVATE -m32)
else()
	target_link_options(fastdl PRIVATE
		-static
		-static-libgcc
		-static-libstdc++)

	# fastdl only imports these Plugin_* functions. Build a small import lib
	# locally so the workflow does not have to build the whole CoD4X server
	# only to obtain plugins/libcom_plugin.a.
	find_program(FASTDL_DLLTOOL
		NAMES dlltool i686-w64-mingw32-dlltool
		REQUIRED)

	set(FASTDL_IMPORT_LIB "${CMAKE_CURRENT_BINARY_DIR}/libcom_plugin.a")
	add_custom_command(
		OUTPUT "${FASTDL_IMPORT_LIB}"
		COMMAND "${FASTDL_DLLTOOL}" -D cod4x18_dedrun.exe -d "${CMAKE_CURRENT_SOURCE_DIR}/exports.def" -l "${FASTDL_IMPORT_LIB}"
		DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/exports.def"
		COMMENT "Generating local fastdl Plugin_* import library")
	add_custom_target(fastdl_import_lib DEPENDS "${FASTDL_IMPORT_LIB}")
	add_dependencies(fastdl fastdl_import_lib)
endif()

target_compile_features(fastdl PRIVATE cxx_std_17)

target_link_libraries(fastdl PUBLIC
	Threads::Threads)

if(WIN32)
	target_link_libraries(fastdl PUBLIC
		"${FASTDL_IMPORT_LIB}"
		Ws2_32)
endif()
