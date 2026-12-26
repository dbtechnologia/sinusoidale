cmake_minimum_required(VERSION 3.13)
project(sinusoidale VERSION 1.4.1 LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Release)
endif()

include(GNUInstallDirs)
find_package(PkgConfig REQUIRED)
pkg_check_modules(SDL2 REQUIRED IMPORTED_TARGET sdl2)
find_package(OpenGL REQUIRED)
find_package(Threads REQUIRED)
option(SINUSOIDALE_SNDFILE "Formatos de áudio extras via libsndfile" ON)
if(SINUSOIDALE_SNDFILE)
  pkg_check_modules(SNDFILE IMPORTED_TARGET sndfile)
endif()
option(SINUSOIDALE_LV2 "Hospedar plugins LV2 (requer lilv)" ON)
if(SINUSOIDALE_LV2)
  pkg_check_modules(LILV IMPORTED_TARGET lilv-0)
endif()

# Otimização portátil: sem instruções específicas de CPU, para rodar em qualquer i386/x86_64.
# Em i386, SSE2 é usado para ponto flutuante se SINUSOIDALE_I386_SSE2=ON (Pentium 4 ou superior).
option(SINUSOIDALE_I386_SSE2 "Usar SSE2 em compilações i386" ON)
if(CMAKE_SYSTEM_PROCESSOR MATCHES "i[3-6]86|x86$" OR CMAKE_SIZEOF_VOID_P EQUAL 4)
  if(SINUSOIDALE_I386_SSE2)
    add_compile_options(-msse2 -mfpmath=sse)
  endif()
endif()

set(IMGUI_DIR ${CMAKE_SOURCE_DIR}/third_party/imgui)
add_library(imgui STATIC
  ${IMGUI_DIR}/imgui.cpp ${IMGUI_DIR}/imgui_draw.cpp ${IMGUI_DIR}/imgui_tables.cpp ${IMGUI_DIR}/imgui_widgets.cpp
  ${IMGUI_DIR}/backends/imgui_impl_sdl2.cpp ${IMGUI_DIR}/backends/imgui_impl_opengl2.cpp)
target_include_directories(imgui PUBLIC ${IMGUI_DIR} ${IMGUI_DIR}/backends)
target_link_libraries(imgui PUBLIC PkgConfig::SDL2 OpenGL::GL)

add_library(miniaudio STATIC ${CMAKE_SOURCE_DIR}/third_party/miniaudio/miniaudio.c)
target_include_directories(miniaudio PUBLIC ${CMAKE_SOURCE_DIR}/third_party/miniaudio)
target_compile_definitions(miniaudio PUBLIC MA_NO_ENGINE MA_NO_NODE_GRAPH MA_NO_RESOURCE_MANAGER MA_NO_GENERATION)
target_link_libraries(miniaudio PUBLIC Threads::Threads ${CMAKE_DL_LIBS} m)

add_executable(sinusoidale
  src/main.cpp src/app.cpp src/widgets.cpp src/ui_arrange.cpp src/ui_editors.cpp src/ui_windows.cpp
  src/engine.cpp src/project.cpp src/dsp.cpp src/instruments.cpp src/generators.cpp
  src/audiofile.cpp src/midifile.cpp src/midiin.cpp src/ladspa_host.cpp src/lv2_host.cpp src/analysis.cpp src/midifx.cpp src/soundbank.cpp src/clap_host.cpp src/presets.cpp src/dsp_pro.cpp src/dsp_pro2.cpp src/instruments_pro.cpp src/spatial.cpp src/vst3_host.cpp src/pouos.cpp
  third_party/vst3/pluginterfaces/base/funknown.cpp src/ui_extra.cpp src/ui_live.cpp)
target_include_directories(sinusoidale PRIVATE src third_party third_party/clap third_party/vst3)
target_link_libraries(sinusoidale PRIVATE imgui miniaudio Threads::Threads ${CMAKE_DL_LIBS})
if(LILV_FOUND)
  message(STATUS "Suporte a LV2: sim (lilv ${LILV_VERSION})")
  target_compile_definitions(sinusoidale PRIVATE SN_HAVE_LV2)
  target_link_libraries(sinusoidale PRIVATE PkgConfig::LILV)
else()
  message(STATUS "Suporte a LV2: não (instale liblilv-dev / lilv)")
endif()
if(CMAKE_CXX_COMPILER_ID MATCHES "GNU" AND CMAKE_CXX_COMPILER_VERSION VERSION_LESS 9)
  target_link_libraries(sinusoidale PRIVATE stdc++fs)
endif()
if(CMAKE_SYSTEM_NAME MATCHES "FreeBSD")
  target_link_libraries(sinusoidale PRIVATE pthread)
endif()

# Teste do motor sem interface (renderização offline)
add_executable(sinusoidale-selftest tests/selftest.cpp
  src/engine.cpp src/project.cpp src/dsp.cpp src/instruments.cpp src/generators.cpp
  src/audiofile.cpp src/midifile.cpp src/ladspa_host.cpp src/lv2_host.cpp src/analysis.cpp src/midifx.cpp src/soundbank.cpp src/clap_host.cpp src/presets.cpp src/dsp_pro.cpp src/dsp_pro2.cpp src/instruments_pro.cpp src/spatial.cpp src/vst3_host.cpp src/pouos.cpp
  third_party/vst3/pluginterfaces/base/funknown.cpp)
target_include_directories(sinusoidale-selftest PRIVATE src third_party third_party/clap third_party/vst3)
target_link_libraries(sinusoidale-selftest PRIVATE miniaudio Threads::Threads ${CMAKE_DL_LIBS})
if(LILV_FOUND)
  target_compile_definitions(sinusoidale-selftest PRIVATE SN_HAVE_LV2)
  target_link_libraries(sinusoidale-selftest PRIVATE PkgConfig::LILV)
endif()
foreach(tgt sinusoidale sinusoidale-selftest)
  if(SNDFILE_FOUND)
    target_compile_definitions(${tgt} PRIVATE SN_HAVE_SNDFILE)
    target_link_libraries(${tgt} PRIVATE PkgConfig::SNDFILE)
  endif()
endforeach()
if(SNDFILE_FOUND)
  message(STATUS "Formatos extras (libsndfile ${SNDFILE_VERSION}): sim")
endif()
enable_testing()
add_test(NAME selftest COMMAND sinusoidale-selftest)

install(DIRECTORY packaging/pouos/ DESTINATION share/sinusoidale/pouos USE_SOURCE_PERMISSIONS)
install(TARGETS sinusoidale RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
install(FILES packaging/linux/sinusoidale.desktop DESTINATION ${CMAKE_INSTALL_DATADIR}/applications)
install(FILES packaging/linux/sinusoidale.svg DESTINATION ${CMAKE_INSTALL_DATADIR}/icons/hicolor/scalable/apps)
install(FILES packaging/linux/sinusoidale.xml DESTINATION ${CMAKE_INSTALL_DATADIR}/mime/packages)
install(FILES README.md LICENSE THIRD_PARTY_LICENSES.md DESTINATION ${CMAKE_INSTALL_DOCDIR})

# Pacote .deb (Debian/Ubuntu) via CPack
set(CPACK_PACKAGE_NAME "sinusoidale")
set(CPACK_PACKAGE_VERSION ${PROJECT_VERSION})
set(CPACK_PACKAGE_CONTACT "Sinusoïdale <sinusoidale@localhost>")
set(CPACK_PACKAGE_DESCRIPTION_SUMMARY "Estação de trabalho de áudio digital (DAW) livre")
set(CPACK_DEBIAN_PACKAGE_DESCRIPTION "Estação de trabalho de áudio digital (DAW) livre
 Gravação multipista de áudio e MIDI, piano roll, partitura, sequenciador
 de passos, grade ao vivo, baterista virtual, músico de sessão, flex de
 tempo e de afinação, comping, masterização assistida e mixer com
 automação e entrada lateral. Instrumentos: sintetizadores subtrativo e
 de tabelas de onda, órgão de rodas fônicas, piano elétrico, modelagem
 física, piano de cauda modelado, FM de 6 operadores, analógico com filtro
 ladder, conjunto de cordas, granular, aditivo, vocoder, bateria, sampler e
 bancos SF2/SFZ. 33 efeitos internos com sobreamostragem onde há
 distorção. Trilhas mono, dual mono, estéreo e binaurais (3D). Hospeda
 plugins VST3, CLAP, LV2 e LADSPA. Exporta WAV, AIFF, CAF, FLAC, ALAC e Ogg,
 em estéreo, mono, dual mono ou binaural.")
set(CPACK_DEBIAN_PACKAGE_HOMEPAGE "https://example.org/sinusoidale")
set(CPACK_DEBIAN_PACKAGE_SECTION "sound")
set(CPACK_DEBIAN_PACKAGE_SHLIBDEPS OFF)
set(CPACK_DEBIAN_PACKAGE_DEPENDS "libsdl2-2.0-0 (>= 2.0.10), libgl1, libc6 (>= 2.28), libstdc++6 (>= 9), libgcc-s1")
if(LILV_FOUND)
  set(CPACK_DEBIAN_PACKAGE_DEPENDS "${CPACK_DEBIAN_PACKAGE_DEPENDS}, liblilv-0-0")
endif()
if(SNDFILE_FOUND)
  set(CPACK_DEBIAN_PACKAGE_DEPENDS "${CPACK_DEBIAN_PACKAGE_DEPENDS}, libsndfile1")
endif()
set(CPACK_DEBIAN_PACKAGE_RECOMMENDS "fonts-dejavu-core, libasound2 | libasound2t64, libpulse0, fluid-soundfont-gm")
set(CPACK_DEBIAN_PACKAGE_SUGGESTS "jackd2, swh-plugins, tap-plugins, x42-plugins, lsp-plugins-lv2, lsp-plugins-clap, dpf-plugins-clap, dragonfly-reverb-clap, lsp-plugins-vst3, dpf-plugins-vst3, dragonfly-reverb-vst3, calf-plugins, zam-plugins, fluid-soundfont-gs, timgm6mb-soundfont")
set(CPACK_DEBIAN_FILE_NAME DEB-DEFAULT)
set(CPACK_STRIP_FILES ON)
set(CPACK_GENERATOR "DEB;TGZ")
include(CPack)
