# Hardening: compiler and linker protections that make a memory error in Doodlebold, Qt or a library harder to turn into
# running someone else's code, for example through a crafted file. None of them changes a floating-point result: they guard the
# stack, check buffer sizes and fix how the program is laid out in memory, and cmake/FloatingPoint.cmake's rules stay as they are.
# All 546 brush-pixel cases were checked identical with them, in the develop and the release builds.
# Included after DOODLEBOLD_SANITIZE is known and before any target is made, so every target, the plugin helper and the plugins
# among them, gets them.
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
  # Stack protector: a function with an array or a local whose address is taken gets a canary between its locals and its return
  # address, checked on return. A buffer overrun on the stack then stops the program instead of returning where the overrun says.
  # Clash protection: a large stack allocation probes each page as it grows, so it can't jump over the guard page into the heap.
  add_compile_options(-fstack-protector-strong -fstack-clash-protection)

  # Position-independent executables: the program and the plugin helper load at a random address each start, as libraries do,
  # so an exploit can't know where their code is. CMake adds -fPIE and -pie once check_pie_supported() has run.
  include(CheckPIESupported)
  check_pie_supported(LANGUAGES C CXX)
  if(NOT CMAKE_CXX_LINK_PIE_SUPPORTED)
    message(FATAL_ERROR "This toolchain can't link position-independent executables")
  endif()
  set(CMAKE_POSITION_INDEPENDENT_CODE ON)
  # CMake builds a static library with -fPIC, the form for shared libraries, in which any function may be replaced by another
  # library's at load time, so calls between the painting files go through a table and aren't inlined. That made soft brushes and
  # Water Color 5 to 8 % slower. Every static library here goes only into executables, so they take -fPIE, which needs no such
  # table; it comes after CMake's -fPIC on the command line, and the last one given wins. The plugins stay -fPIC.
  add_compile_options("$<$<STREQUAL:$<TARGET_PROPERTY:TYPE>,STATIC_LIBRARY>:-fPIE>")

  # Full RELRO: every library function is bound at start (now) and the tables that hold their addresses are then made read-only
  # (relro), so a write past a buffer can't redirect a later call. In the plugin helper it also means no lazy binding once its
  # system calls are restricted.
  add_link_options(LINKER:-z,relro,-z,now)

  # FORTIFY_SOURCE: glibc's memcpy, strcpy, read, snprintf and the like check the destination's size where the compiler knows it,
  # and stop the program on an overflow. Level 3 also checks sizes known only at run time (__builtin_dynamic_object_size); level 2
  # checks only sizes fixed at compile time. It needs optimisation, so not in a Debug build, where glibc warns. The sanitizer
  # builds go without it: AddressSanitizer replaces the same functions, and the two together report wrongly or not at all.
  # -U first: some systems' compilers (Ubuntu's, which builds the AppImage) define their own level, and redefining it warns.
  set(DOODLEBOLD_FORTIFY_LEVEL 3)
  if(NOT DOODLEBOLD_SANITIZE)
    add_compile_options("$<$<NOT:$<CONFIG:Debug>>:-U_FORTIFY_SOURCE>"
                        "$<$<NOT:$<CONFIG:Debug>>:-D_FORTIFY_SOURCE=${DOODLEBOLD_FORTIFY_LEVEL}>")
  endif()
elseif(MINGW)
  # The stack protector, as on Linux. MinGW-w64's runtime has __stack_chk_fail, so no libssp DLL is needed beside the exe; the
  # flag goes to the link too, so the driver brings in whatever the toolchain wants. Address randomisation and no-execute data are
  # binutils' defaults for Windows.
  add_compile_options(-fstack-protector-strong)
  add_link_options(-fstack-protector-strong)
elseif(MSVC)
  # Control Flow Guard: an indirect call (a virtual function, a function pointer) may only go to the start of a function the
  # linker listed, not into the middle of one an attacker picked. Compiler and linker both need the flag.
  add_compile_options(/guard:cf)
  add_link_options(/guard:cf)
  # CET shadow stack: on processors and Windows versions that have it, return addresses are kept on a second stack the program
  # can't write, and a return to a changed address stops the program. x86 and x64 only.
  if(CMAKE_CXX_COMPILER_ARCHITECTURE_ID MATCHES "^(x64|X86)$")
    add_link_options(/CETCOMPAT)
  endif()
endif()
