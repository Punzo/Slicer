# Install script (SlicerBlockInstallQt.cmake, Linux): Qt 6.12 libQt6Multimedia
# links the libraries of VA-API (libva.so.2, libva-drm.so.2) directly, for
# vaErrorStr only, so that the application does not start on a system without
# VA-API. Qt 6.11 loaded VA-API only through its stubs (libQt6FFmpegStub-va*,
# installed with FFmpeg), which load the libraries of the system when it has
# them, as FFmpeg still does. The installed libQt6Multimedia gets the stub in
# place of libva.so.2, and loses libva-drm.so.2 (none of its functions used).
#
# SlicerQtMultimedia_LIB_DIR: the folder of the installed Qt libraries.
set(_dir "${SlicerQtMultimedia_LIB_DIR}")
if(NOT IS_ABSOLUTE "${_dir}")
  set(_dir "$ENV{DESTDIR}${CMAKE_INSTALL_PREFIX}/${_dir}")
endif()
file(GLOB _libraries LIST_DIRECTORIES false "${_dir}/libQt6Multimedia.so.6.*")
list(FILTER _libraries EXCLUDE REGEX "\\.debug$")
foreach(_library IN LISTS _libraries)
  if(IS_SYMLINK "${_library}")
    continue()
  endif()
  find_program(SlicerQtMultimedia_PATCHELF patchelf)
  if(NOT SlicerQtMultimedia_PATCHELF)
    message(FATAL_ERROR "patchelf is needed to install ${_library}")
  endif()
  execute_process(COMMAND "${SlicerQtMultimedia_PATCHELF}" --print-needed "${_library}"
    OUTPUT_VARIABLE _needed COMMAND_ERROR_IS_FATAL ANY)
  string(REPLACE "\n" ";" _needed "${_needed}")
  # (list(FIND): the policies of an install script are the old ones)
  list(FIND _needed "libva.so.2" _va)
  list(FIND _needed "libva-drm.so.2" _va_drm)
  if(_va EQUAL -1)
    continue()
  endif()
  if(NOT EXISTS "${_dir}/libQt6FFmpegStub-va.so.2")
    message(FATAL_ERROR "libQt6FFmpegStub-va.so.2 is not installed next to ${_library}")
  endif()
  set(_arguments --replace-needed libva.so.2 libQt6FFmpegStub-va.so.2)
  if(NOT _va_drm EQUAL -1)
    list(APPEND _arguments --remove-needed libva-drm.so.2)
  endif()
  execute_process(COMMAND "${SlicerQtMultimedia_PATCHELF}" ${_arguments} "${_library}"
    COMMAND_ERROR_IS_FATAL ANY)
  message(STATUS "VA-API of ${_library}: through libQt6FFmpegStub-va.so.2")
endforeach()
