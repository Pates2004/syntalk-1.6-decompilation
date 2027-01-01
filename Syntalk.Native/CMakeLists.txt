cmake_minimum_required(VERSION 3.20)
project(SynTalkNative LANGUAGES CXX)

if(MSVC)
    add_compile_options(/EHsc)
endif()

add_library(syntalk_voice STATIC SalsVoice.cpp SalsRender.cpp PolishGraphemes.cpp PolishWordContext.cpp
    PolishDictionary.cpp PolishNumbers.cpp PolishCalendar.cpp PolishSpeech.cpp)
target_include_directories(syntalk_voice PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}")
target_compile_features(syntalk_voice PUBLIC cxx_std_20)

if(WIN32)
    add_library(SynTalkNative SHARED WindowsVoice.cpp WindowsVoice.def)
    target_link_libraries(SynTalkNative PRIVATE syntalk_voice)
endif()

include(CTest)
if(BUILD_TESTING)
    add_executable(sals_voice_test ../tests/SalsVoiceTest.cpp)
    target_link_libraries(sals_voice_test PRIVATE syntalk_voice)
    set(SYNTALK_RUNTIME_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../Syntalk.LegacyHost/runtime"
        CACHE PATH "Local directory containing the two SALS banks and the original client.exp")
    set(runtime "${SYNTALK_RUNTIME_DIR}")
    add_test(NAME sals_voice COMMAND sals_voice_test "${runtime}")
    set(SYNTALK_REFERENCE_DIR "" CACHE PATH "Directory with original SynTalk PCM and unit traces")
    if(SYNTALK_REFERENCE_DIR)
        add_test(NAME sals_reference COMMAND sals_voice_test "${runtime}"
            "${SYNTALK_REFERENCE_DIR}/OriginalFullUnits.pcm" "${SYNTALK_REFERENCE_DIR}")
    endif()
    set(alof "${CMAKE_CURRENT_SOURCE_DIR}/../Gregory/syntalk/windows-extract/Speech/SynTalk")
    set(alof8 "${CMAKE_CURRENT_SOURCE_DIR}/../Gregory/syntalk/SynTalk/Program Files/Neurosoft/SynTalk/PL_22.ALF")
    if(EXISTS "${alof}/Pln_22.alf" AND EXISTS "${alof}/Pln_08.alf" AND EXISTS "${alof8}")
        add_test(NAME alof_reference COMMAND sals_voice_test --alof "${alof}" "${alof8}" "${runtime}/client.exp")
    endif()
    set(SYNTALK_SALU_REFERENCE_DIR "" CACHE PATH "Directory with SALU banks written by SynTalk 1.6.0.8")
    if(SYNTALK_SALU_REFERENCE_DIR)
        add_test(NAME salu_reference COMMAND sals_voice_test --salu
            "${SYNTALK_SALU_REFERENCE_DIR}" "${runtime}/client.exp")
    endif()
    set(SYNTALK_UNIT_DIRECTORY_REFERENCE_DIR "" CACHE PATH "Parent of the SynTalk SWAV and AU unit fixtures")
    if(SYNTALK_UNIT_DIRECTORY_REFERENCE_DIR AND SYNTALK_SALU_REFERENCE_DIR)
        add_test(NAME unit_directory_reference COMMAND sals_voice_test --unit-directories
            "${SYNTALK_UNIT_DIRECTORY_REFERENCE_DIR}" "${runtime}" "${SYNTALK_SALU_REFERENCE_DIR}")
    endif()
endif()
