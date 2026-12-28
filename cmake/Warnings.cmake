# doodlebold_set_warnings(<target>): the warnings for the project's own code, C and C++. Qt's headers come in through its
# imported targets and miniz's through a SYSTEM include folder, so neither is warned about.
# -Wno-sign-conversion: Clang's -Wconversion takes signed/unsigned mixes in too. The code was written with GCC, whose -Wconversion
# leaves them out in C++, and has some; -Wsign-compare (in -Wextra) still flags the comparisons.
function(doodlebold_set_warnings target)
  if(MSVC)
    target_compile_options(${target} PRIVATE /W4 /permissive- /utf-8 $<$<BOOL:${DOODLEBOLD_WARNINGS_AS_ERRORS}>:/WX>)
  else()
    target_compile_options(${target} PRIVATE -Wall -Wextra -Wpedantic -Wshadow -Wconversion -Wno-sign-conversion
                           $<$<BOOL:${DOODLEBOLD_WARNINGS_AS_ERRORS}>:-Werror>)
  endif()
endfunction()
