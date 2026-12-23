if(NOT CMAKE_CROSSCOMPILING)
  find_package(PkgConfig QUIET)
  pkg_check_modules(PC_WAVPACK wavpack)
endif()

set_extra_dirs_lib(WAVPACK wavpack)
find_library(WAVPACK_LIBRARY
  NAMES wavpack
  HINTS ${HINTS_WAVPACK_LIBDIR} ${PC_WAVPACK_LIBDIR} ${PC_WAVPACK_LIBRARY_DIRS}
  PATHS ${PATHS_WAVPACK_LIBDIR}
  ${CROSSCOMPILING_NO_CMAKE_SYSTEM_PATH}
)
set_extra_dirs_include(WAVPACK wavpack "${WAVPACK_LIBRARY}")
find_path(WAVPACK_INCLUDEDIR wavpack.h
  PATH_SUFFIXES wavpack
  HINTS ${HINTS_WAVPACK_INCLUDEDIR} ${PC_WAVPACK_INCLUDE_DIRS}
  PATHS ${PATHS_WAVPACK_INCLUDEDIR}
  ${CROSSCOMPILING_NO_CMAKE_SYSTEM_PATH}
)

include(FindPackageHandleStandardArgs)
find_package_handle_standard_args(Wavpack DEFAULT_MSG WAVPACK_LIBRARY WAVPACK_INCLUDEDIR)

mark_as_advanced(WAVPACK_LIBRARY WAVPACK_INCLUDEDIR)

set(WAVPACK_LIBRARIES ${WAVPACK_LIBRARY})
set(WAVPACK_INCLUDE_DIRS ${WAVPACK_INCLUDEDIR})

if(WAVPACK_FOUND)
  is_bundled(WAVPACK_BUNDLED "${WAVPACK_LIBRARY}")
  if(WAVPACK_BUNDLED AND TARGET_OS STREQUAL "windows")
    set(WAVPACK_COPY_FILES
      "${EXTRA_WAVPACK_LIBDIR}/libwavpack-1.dll"
    )
  else()
    set(WAVPACK_COPY_FILES)
  endif()
else()
  # Android and other cross builds have no system Wavpack. Keep the bundled
  # decoder so those targets still configure.
  set(WAVPACK_SRC_DIR src/engine/external/wavpack)
  set_src(WAVPACK_SRC GLOB ${WAVPACK_SRC_DIR}
    common_utils.c
    decorr_tables.h
    decorr_utils.c
    entropy_utils.c
    extra1.c
    extra2.c
    license.txt
    open_filename.c
    open_legacy.c
    open_raw.c
    open_utils.c
    read_words.c
    tag_utils.c
    tags.c
    unpack.c
    unpack_floats.c
    unpack_seek.c
    unpack_utils.c
    wavpack.h
    wavpack_local.h
    wavpack_version.h
    write_words.c
  )
  add_library(wavpack EXCLUDE_FROM_ALL OBJECT ${WAVPACK_SRC})
  set(WAVPACK_DEP $<TARGET_OBJECTS:wavpack>)
  set(WAVPACK_INCLUDEDIR ${WAVPACK_SRC_DIR})
  set(WAVPACK_INCLUDE_DIRS ${WAVPACK_INCLUDEDIR})
  set(WAVPACK_LIBRARIES)

  list(APPEND TARGETS_DEP wavpack)

  include(FindPackageHandleStandardArgs)
  find_package_handle_standard_args(Wavpack DEFAULT_MSG WAVPACK_INCLUDEDIR)
  set(WAVPACK_BUNDLED ON)
endif()
