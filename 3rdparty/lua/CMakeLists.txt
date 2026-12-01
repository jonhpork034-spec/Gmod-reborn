# LuaJIT 2.1 (GC64) + sol2 for the Sandbox server.
#
# LuaJIT has no upstream CMake build, so this driver project invokes its
# Makefile with the flags we require and exposes the result as standard CMake
# targets. Build it once before the waf build:
#
#   cmake -S 3rdparty/lua -B 3rdparty/lua/Build/Linux_Release -DCMAKE_BUILD_TYPE=Release
#   cmake --build 3rdparty/lua/Build/Linux_Release -j$(nproc)
#
# The waf build looks for:
#   ../../3rdparty/lua/luajit/src/libluajit.a
#   ../../3rdparty/lua/sol2/include/sol/sol.hpp

cmake_minimum_required(VERSION 3.16)
project(sandbox_lua_deps LANGUAGES C)

set(LUAJIT_DIR "${CMAKE_CURRENT_LIST_DIR}/luajit")
set(LUAJIT_SRC "${LUAJIT_DIR}/src")
set(LUAJIT_LIB "${LUAJIT_SRC}/libluajit.a")
set(SOL2_INCLUDE "${CMAKE_CURRENT_LIST_DIR}/sol2/include")

if(NOT EXISTS "${LUAJIT_SRC}/Makefile")
	message(FATAL_ERROR "LuaJIT sources are missing at ${LUAJIT_SRC}")
endif()

if(NOT EXISTS "${SOL2_INCLUDE}/sol/sol.hpp")
	message(FATAL_ERROR "sol2 headers are missing at ${SOL2_INCLUDE}")
endif()

# GC64 keeps Lua objects and userdata addressable on 64-bit systems. FFI is
# removed at compile time: the Sandbox Lua state must never expose raw C
# pointers. PIC is required because libluajit.a is linked into hl_amd64.so.
set(LUAJIT_XCFLAGS "-DLUAJIT_ENABLE_GC64 -DLUAJIT_DISABLE_FFI")
set(LUAJIT_TARGET_CFLAGS "-fPIC")

include(ProcessorCount)
ProcessorCount(LUAJIT_JOBS)
if(LUAJIT_JOBS EQUAL 0)
	set(LUAJIT_JOBS 4)
endif()

find_program(MAKE_EXECUTABLE NAMES gmake make REQUIRED)

# LuaJIT's Makefile always builds in-tree and tracks its own object timestamps,
# so invoking it on every CMake build is cheap after the first one and also
# picks up source changes without extra dependency lists.
add_custom_target(build_luajit ALL
	COMMAND "${MAKE_EXECUTABLE}" -C "${LUAJIT_SRC}"
		BUILDMODE=static
		CC=${CMAKE_C_COMPILER}
		TARGET_CFLAGS=${LUAJIT_TARGET_CFLAGS}
		XCFLAGS=${LUAJIT_XCFLAGS}
		-j${LUAJIT_JOBS}
	BYPRODUCTS "${LUAJIT_LIB}"
	COMMENT "Building LuaJIT 2.1 (GC64, no FFI)"
	VERBATIM
)

add_library(luajit STATIC IMPORTED GLOBAL)
set_target_properties(luajit PROPERTIES
	IMPORTED_LOCATION "${LUAJIT_LIB}"
	INTERFACE_INCLUDE_DIRECTORIES "${LUAJIT_SRC}"
	INTERFACE_COMPILE_DEFINITIONS "LUAJIT_ENABLE_GC64"
)
add_dependencies(luajit build_luajit)

add_library(sol2 INTERFACE)
set_target_properties(sol2 PROPERTIES
	INTERFACE_INCLUDE_DIRECTORIES "${SOL2_INCLUDE}"
)

add_library(sandbox_lua_deps INTERFACE)
target_link_libraries(sandbox_lua_deps INTERFACE luajit sol2)
