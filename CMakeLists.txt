cmake_minimum_required(VERSION 3.24)
project(audio-tool VERSION 0.1.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# The web server builds only the CLI, on Linux, from distribution packages:
#   cmake -B build -DAUDIO_TOOL_GUI=OFF -DAUDIO_TOOL_ASR=OFF
option(AUDIO_TOOL_GUI "Build the desktop application" ON)
option(AUDIO_TOOL_ASR "Build speech-to-text (whisper.cpp)" ON)

if(MSVC)
    add_compile_definitions(_USE_MATH_DEFINES NOMINMAX)
endif()

# Core library
add_library(audio_core STATIC
    src/core/AudioFile.cpp
    src/core/Formats.cpp
    src/core/RmsAnalyzer.cpp
    src/core/Framing.cpp
    src/core/Stft.cpp
    src/core/Markers.cpp
    src/core/CompositeScore.cpp
    src/core/SpectralCleaner.cpp
    src/core/Editor.cpp
    src/core/MarkerExports.cpp
    src/core/Session.cpp
    src/core/Logger.cpp
    src/core/Pipeline.cpp
    src/core/detectors/PauseDetector.cpp
    src/core/detectors/TransientDetector.cpp
    src/core/detectors/BreathDetector.cpp
    src/core/ml/OnnxInference.cpp
    src/core/Loudness.cpp
    src/core/Leveler.cpp
    src/core/Biquad.cpp
    src/core/VoiceFilters.cpp
    src/core/Repair.cpp
    src/core/NoiseReducer.cpp
    src/core/RoomTone.cpp
    src/core/RoomToneFill.cpp
    src/core/PodcastExport.cpp
    src/core/Polish.cpp
    src/core/Sync.cpp
    src/core/Resampler.cpp
    src/core/Transcript.cpp
    src/core/Fillers.cpp
)

target_include_directories(audio_core PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/src/core/include
)

# vcpkg ships CMake configs for these; Linux distributions ship pkg-config files.
find_package(SndFile CONFIG QUIET)
if(NOT TARGET SndFile::sndfile)
    find_package(PkgConfig REQUIRED)
    pkg_check_modules(SNDFILE REQUIRED IMPORTED_TARGET sndfile>=1.1)
    add_library(SndFile::sndfile ALIAS PkgConfig::SNDFILE)
endif()
if(DEFINED CMAKE_TOOLCHAIN_FILE)
    find_package(FFTW3 CONFIG REQUIRED)
else()
    find_package(PkgConfig REQUIRED)
    pkg_check_modules(FFTW3 REQUIRED IMPORTED_TARGET fftw3)
    add_library(FFTW3::fftw3 ALIAS PkgConfig::FFTW3)
endif()
find_package(Eigen3 CONFIG REQUIRED)
find_package(nlohmann_json CONFIG REQUIRED)

target_link_libraries(audio_core PUBLIC
    SndFile::sndfile
    FFTW3::fftw3
    Eigen3::Eigen
    nlohmann_json::nlohmann_json
)

# Speech-to-text (whisper.cpp). Kept out of audio_core so the GUI and anything
# else linking the core do not pull in whisper/ggml; the CLI and tests link it.
if(AUDIO_TOOL_ASR)
    find_package(whisper CONFIG REQUIRED)
    add_library(audio_asr STATIC src/asr/Transcriber.cpp)
    target_link_libraries(audio_asr PUBLIC audio_core PRIVATE whisper)
else()
    add_library(audio_asr STATIC src/asr/TranscriberStub.cpp)
    target_link_libraries(audio_asr PUBLIC audio_core)
endif()

# Desktop application
if(AUDIO_TOOL_GUI)
add_executable(audio_tool
    src/app/main.cpp
    src/app/App.cpp
    src/app/ReviewView.cpp
    src/app/PolishView.cpp
    src/app/TranscriptView.cpp
    src/app/SyncView.cpp
    src/app/Theme.cpp
    src/app/Icons.cpp
    src/app/Resources.cpp
    src/app/WavePeaks.cpp
    src/app/Screenshot.cpp
)

find_package(glfw3 CONFIG REQUIRED)
find_package(imgui CONFIG REQUIRED)
find_package(implot CONFIG REQUIRED)
find_package(portaudio CONFIG REQUIRED)
find_package(OpenGL REQUIRED)
find_package(NanoSVG CONFIG REQUIRED)
find_package(Stb REQUIRED)

target_link_libraries(audio_tool PRIVATE
    audio_core
    glfw
    imgui::imgui
    implot::implot
    portaudio
    OpenGL::GL
    NanoSVG::nanosvg
    NanoSVG::nanosvgrast
)
target_include_directories(audio_tool PRIVATE ${Stb_INCLUDE_DIR})

# UI strings use a few non-ASCII typographic characters (middle dot, arrows).
if(MSVC)
    target_compile_options(audio_tool PRIVATE /utf-8)
endif()

# roomtone branding: fonts (IBM Plex, OFL), stroke icons and the app icon are
# compiled into the executable as Win32 resources (app.rc), so the portable
# build needs no assets folder. Elsewhere they load from the source tree.
if(WIN32)
    target_link_libraries(audio_tool PRIVATE opengl32)
    target_sources(audio_tool PRIVATE src/common/utf8.manifest src/app/app.rc)
    set_source_files_properties(src/app/app.rc PROPERTIES
        OBJECT_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/src/app/resources/roomtone.ico")
else()
    target_compile_definitions(audio_tool PRIVATE
        ROOMTONE_RESOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}/src/app/resources")
endif()
endif()  # AUDIO_TOOL_GUI

# Headless CLI (no GUI dependencies)
add_executable(audio_tool_cli
    src/cli/main.cpp
)

target_link_libraries(audio_tool_cli PRIVATE
    audio_core
    audio_asr
    nlohmann_json::nlohmann_json
)

if(WIN32)
    target_sources(audio_tool_cli PRIVATE src/common/utf8.manifest)
else()
    target_sources(audio_tool_cli PRIVATE src/cli/SpillAlloc.cpp)
endif()

# Unit tests
enable_testing()
find_package(Catch2 CONFIG REQUIRED)

add_executable(audio_tests
    tests/unit/test_rms.cpp
    tests/unit/test_pause.cpp
    tests/unit/test_transient.cpp
    tests/unit/test_stft.cpp
    tests/unit/test_breath.cpp
    tests/unit/test_markers.cpp
    tests/unit/test_composite.cpp
    tests/unit/test_audio_file.cpp
    tests/unit/test_formats.cpp
    tests/unit/test_marker_exports.cpp
    tests/unit/test_session.cpp
    tests/unit/test_pipeline.cpp
    tests/unit/test_editor.cpp
    tests/unit/test_cleaner.cpp
    tests/unit/test_loudness.cpp
    tests/unit/test_leveler.cpp
    tests/unit/test_biquad.cpp
    tests/unit/test_voice_filters.cpp
    tests/unit/test_repair.cpp
    tests/unit/test_noise_reducer.cpp
    tests/unit/test_room_tone.cpp
    tests/unit/test_room_tone_fill.cpp
    tests/unit/test_podcast_export.cpp
    tests/unit/test_polish.cpp
    tests/unit/test_sync.cpp
    tests/unit/test_resampler.cpp
    tests/unit/test_transcript.cpp
    tests/unit/test_fillers.cpp
    tests/unit/test_polish_channels.cpp
)
if(AUDIO_TOOL_ASR)
    target_sources(audio_tests PRIVATE tests/unit/test_transcriber.cpp)
endif()

target_compile_definitions(audio_tests PRIVATE TEST_FIXTURES_DIR="${CMAKE_SOURCE_DIR}/tests/fixtures")

target_include_directories(audio_tests PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/tests/unit
)

target_link_libraries(audio_tests PRIVATE
    audio_core
    audio_asr
    Catch2::Catch2WithMain
)

include(CTest)
include(Catch)
catch_discover_tests(audio_tests)
