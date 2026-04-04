cmake_minimum_required(VERSION 3.16)
project(fastdl VERSION 1.0.0 LANGUAGES CXX)

find_package(Threads REQUIRED)

add_library(fastdl SHARED)

target_sources(fastdl PRIVATE
	src/Base.hpp
	src/Main.cpp)

target_include_directories(fastdl PUBLIC
	src
	..)

set_target_properties(fastdl PROPERTIES
	PREFIX ""
	OUTPUT_NAME fastdl
	LIBRARY_OUTPUT_DIRECTORY ../../../../bin
	RUNTIME_OUTPUT_DIRECTORY ../../../../bin)

if(WIN32)
	target_link_options(fastdl PRIVATE
		-static
		-static-libgcc
		-static-libstdc++)
endif()

target_compile_features(fastdl PRIVATE cxx_std_17)

target_link_libraries(fastdl PUBLIC
	$<$<BOOL:${WIN32}>:com_plugin>
	Threads::Threads
	$<$<BOOL:${WIN32}>:Ws2_32>)

target_link_directories(fastdl PUBLIC ..)
