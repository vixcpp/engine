add_executable(vix_diagnostics_consumer_tests DiagnosticsConsumerTests.cpp)
target_link_libraries(vix_diagnostics_consumer_tests PRIVATE vix::diagnostics)
add_test(NAME vix_diagnostics_consumer_tests COMMAND vix_diagnostics_consumer_tests)
add_executable(vix_diagnostics_compiler_evidence_tests CompilerEvidenceTests.cpp)
target_link_libraries(vix_diagnostics_compiler_evidence_tests PRIVATE vix::diagnostics)
add_test(NAME vix_diagnostics_compiler_evidence_tests COMMAND vix_diagnostics_compiler_evidence_tests)
if (CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang" AND NOT MSVC)
  find_package(Python3 COMPONENTS Interpreter QUIET)
  if (Python3_Interpreter_FOUND)
    add_test(NAME vix_diagnostics_compiler_matrix
      COMMAND ${Python3_EXECUTABLE}
        ${CMAKE_CURRENT_SOURCE_DIR}/DiagnosticsCompilerMatrixTest.py
        --consumer $<TARGET_FILE:vix_diagnostics_consumer_tests>
        --compiler ${CMAKE_CXX_COMPILER})
  endif()
endif()

if (VIX_ENGINE_DIAGNOSTICS_ONLY)
  return()
endif()

add_executable(vix_engine_qualification_arguments_tests QualificationArgumentsTests.cpp)
target_link_libraries(vix_engine_qualification_arguments_tests PRIVATE vix::env)
add_test(NAME vix_engine_qualification_arguments_tests COMMAND vix_engine_qualification_arguments_tests)

if (WIN32)
  add_executable(vix_engine_windows_environment_tests WindowsEnvironmentTests.cpp)
  target_compile_features(vix_engine_windows_environment_tests PRIVATE cxx_std_20)
  add_test(NAME vix_engine_windows_environment_tests COMMAND vix_engine_windows_environment_tests)
  set_tests_properties(vix_engine_windows_environment_tests PROPERTIES TIMEOUT 30)
endif()

add_executable(vix_engine_executable_environment_tests ExecutableEnvironmentTests.cpp)
target_link_libraries(vix_engine_executable_environment_tests PRIVATE vix::engine vix::env)
add_test(NAME vix_engine_executable_environment_tests COMMAND vix_engine_executable_environment_tests)

add_executable(vix_engine_native_environment_contract_tests NativeEnvironmentContractTests.cpp)
target_link_libraries(vix_engine_native_environment_contract_tests PRIVATE vix::engine)
add_test(NAME vix_engine_native_environment_contract_tests COMMAND vix_engine_native_environment_contract_tests)

add_executable(vix_engine_model_tests
  EngineModelTests.cpp
)
target_link_libraries(vix_engine_model_tests PRIVATE vix::engine)
add_test(NAME vix_engine_model_tests COMMAND vix_engine_model_tests)

add_executable(vix_engine_native_compile_command_tests
  NativeCompileCommandTests.cpp ../src/GnuNativeCompileCommand.cpp ../src/NativeCompileUsage.cpp)
target_include_directories(vix_engine_native_compile_command_tests PRIVATE ../include)
add_test(NAME vix_engine_native_compile_command_tests COMMAND vix_engine_native_compile_command_tests)

add_executable(vix_engine_msvc_compile_command_tests MsvcNativeCompileCommandTests.cpp
  ../src/NativeCompileCommand.cpp ../src/GnuNativeCompileCommand.cpp ../src/NativeCompileUsage.cpp)
target_include_directories(vix_engine_msvc_compile_command_tests PRIVATE ../include)
find_package(Threads REQUIRED)
target_link_libraries(vix_engine_msvc_compile_command_tests PRIVATE Threads::Threads)
add_test(NAME vix_engine_msvc_compile_command_tests COMMAND vix_engine_msvc_compile_command_tests)
add_executable(vix_engine_windows_arguments_tests WindowsArgumentsTests.cpp)
target_include_directories(vix_engine_windows_arguments_tests PRIVATE ../include)
target_compile_features(vix_engine_windows_arguments_tests PRIVATE cxx_std_20)
add_test(NAME vix_engine_windows_arguments_tests COMMAND vix_engine_windows_arguments_tests)
add_executable(vix_engine_msvc_native_build_controls_tests MsvcNativeBuildControlsTests.cpp)
target_link_libraries(vix_engine_msvc_native_build_controls_tests PRIVATE vix::engine)
add_test(NAME vix_engine_msvc_native_build_controls_tests COMMAND vix_engine_msvc_native_build_controls_tests)
add_executable(vix_engine_native_archive_command_tests NativeArchiveCommandTests.cpp)
target_link_libraries(vix_engine_native_archive_command_tests PRIVATE vix::engine)
add_test(NAME vix_engine_native_archive_command_tests COMMAND vix_engine_native_archive_command_tests)
add_executable(vix_engine_native_host_environment_tests NativeHostEnvironmentTests.cpp)
target_link_libraries(vix_engine_native_host_environment_tests PRIVATE vix::engine vix::env ${VIX_ENGINE_JSON_TARGET})
add_test(NAME vix_engine_native_host_environment_tests COMMAND vix_engine_native_host_environment_tests)
set_tests_properties(vix_engine_native_host_environment_tests PROPERTIES TIMEOUT 30)
add_executable(vix_engine_msvc_link_command_tests MsvcNativeLinkCommandTests.cpp)
target_link_libraries(vix_engine_msvc_link_command_tests PRIVATE vix::engine)
add_test(NAME vix_engine_msvc_link_command_tests COMMAND vix_engine_msvc_link_command_tests)
set_tests_properties(vix_engine_msvc_link_command_tests PROPERTIES TIMEOUT 120)
add_executable(vix_engine_msvc_link_environment_tests MsvcNativeLinkEnvironmentTests.cpp)
target_link_libraries(vix_engine_msvc_link_environment_tests PRIVATE vix::engine)
add_test(NAME vix_engine_msvc_link_environment_tests COMMAND vix_engine_msvc_link_environment_tests)
add_executable(vix_engine_msvc_compiler_facts_tests MsvcCompilerFactsTests.cpp)
target_link_libraries(vix_engine_msvc_compiler_facts_tests PRIVATE vix::engine Threads::Threads)
add_test(NAME vix_engine_msvc_compiler_facts_tests COMMAND vix_engine_msvc_compiler_facts_tests)
add_executable(vix_engine_msvc_compiler_probe_tests MsvcCompilerProbeTests.cpp)
target_link_libraries(vix_engine_msvc_compiler_probe_tests PRIVATE vix::engine)
add_test(NAME vix_engine_msvc_compiler_probe_tests COMMAND vix_engine_msvc_compiler_probe_tests)
set_tests_properties(vix_engine_msvc_compiler_probe_tests PROPERTIES TIMEOUT 60)
add_executable(vix_engine_coff_directive_evidence_tests CoffDirectiveEvidenceTests.cpp)
target_link_libraries(vix_engine_coff_directive_evidence_tests PRIVATE vix::engine)
add_test(NAME vix_engine_coff_directive_evidence_tests COMMAND vix_engine_coff_directive_evidence_tests)
add_executable(vix_engine_msvc_coff_link_evidence_tests MsvcCoffLinkEvidenceTests.cpp)
target_link_libraries(vix_engine_msvc_coff_link_evidence_tests PRIVATE vix::engine)
add_test(NAME vix_engine_msvc_coff_link_evidence_tests COMMAND vix_engine_msvc_coff_link_evidence_tests)
add_executable(vix_engine_msvc_link_inputs_tests MsvcNativeLinkInputsTests.cpp)
target_link_libraries(vix_engine_msvc_link_inputs_tests PRIVATE vix::engine)
add_test(NAME vix_engine_msvc_link_inputs_tests COMMAND vix_engine_msvc_link_inputs_tests)
set_tests_properties(vix_engine_msvc_link_inputs_tests PROPERTIES TIMEOUT 60)
add_executable(vix_engine_native_link_input_execution_tests NativeLinkInputExecutionTests.cpp)
target_link_libraries(vix_engine_native_link_input_execution_tests PRIVATE vix::engine vix::env)
add_executable(vix_engine_native_linker_identity_tests NativeLinkerIdentityTests.cpp)
target_link_libraries(vix_engine_native_linker_identity_tests PRIVATE vix::engine)
if(MINGW)
  target_link_options(vix_engine_native_link_input_execution_tests PRIVATE -municode)
  target_link_options(vix_engine_native_linker_identity_tests PRIVATE -municode)
endif()
add_test(NAME vix_engine_native_link_input_execution_tests COMMAND vix_engine_native_link_input_execution_tests)
set_tests_properties(vix_engine_native_link_input_execution_tests PROPERTIES TIMEOUT 60)
add_test(NAME vix_engine_native_linker_identity_tests COMMAND vix_engine_native_linker_identity_tests)
if(MINGW)
  target_link_options(vix_engine_msvc_compiler_facts_tests PRIVATE -municode)
  target_link_options(vix_engine_msvc_compiler_probe_tests PRIVATE -municode)
  target_link_options(vix_engine_coff_directive_evidence_tests PRIVATE -municode)
endif()
find_program(VIX_ENGINE_TEST_MSVC_CLANG NAMES clang-17 clang)
if(VIX_ENGINE_TEST_MSVC_CLANG)
  add_test(NAME vix_engine_msvc_clang_compiler_facts_tests COMMAND vix_engine_msvc_compiler_facts_tests "${VIX_ENGINE_TEST_MSVC_CLANG}")
  set_tests_properties(vix_engine_msvc_clang_compiler_facts_tests PROPERTIES TIMEOUT 120)
  add_test(NAME vix_engine_clang_coff_directive_evidence_tests COMMAND vix_engine_coff_directive_evidence_tests "${VIX_ENGINE_TEST_MSVC_CLANG}")
  set_tests_properties(vix_engine_clang_coff_directive_evidence_tests PROPERTIES TIMEOUT 120)
endif()
add_executable(vix_engine_windows_usn_record_tests WindowsUsnRecordTests.cpp)
target_compile_features(vix_engine_windows_usn_record_tests PRIVATE cxx_std_20)
add_test(NAME vix_engine_windows_usn_record_tests COMMAND vix_engine_windows_usn_record_tests)
add_executable(vix_engine_windows_reparse_record_tests WindowsReparseRecordTests.cpp)
target_compile_features(vix_engine_windows_reparse_record_tests PRIVATE cxx_std_20)
target_include_directories(vix_engine_windows_reparse_record_tests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../include)
add_test(NAME vix_engine_windows_reparse_record_tests COMMAND vix_engine_windows_reparse_record_tests)
add_executable(vix_engine_native_file_binding_tests NativeFileBindingTests.cpp)
target_link_libraries(vix_engine_native_file_binding_tests PRIVATE vix::engine)
add_test(NAME vix_engine_native_file_binding_tests COMMAND vix_engine_native_file_binding_tests)
add_executable(vix_engine_native_public_headers_tests NativePublicHeadersTests.cpp)
target_link_libraries(vix_engine_native_public_headers_tests PRIVATE vix::engine)
add_test(NAME vix_engine_native_public_headers_tests COMMAND vix_engine_native_public_headers_tests)
add_executable(vix_engine_native_cache_user_path_tests NativeCacheUserPathTests.cpp)
target_link_libraries(vix_engine_native_cache_user_path_tests PRIVATE vix::engine vix::env)
add_test(NAME vix_engine_native_cache_user_path_tests COMMAND vix_engine_native_cache_user_path_tests)
add_executable(vix_engine_content_hash_stream_tests ContentHashStreamTests.cpp)
target_link_libraries(vix_engine_content_hash_stream_tests PRIVATE vix::engine)
add_test(NAME vix_engine_content_hash_stream_tests COMMAND vix_engine_content_hash_stream_tests)
if(WIN32)
  add_executable(vix_engine_windows_input_file_tests WindowsInputFileTests.cpp)
  target_link_libraries(vix_engine_windows_input_file_tests PRIVATE vix::engine)
  add_test(NAME vix_engine_windows_input_file_tests COMMAND vix_engine_windows_input_file_tests)
  set_tests_properties(vix_engine_windows_input_file_tests PROPERTIES TIMEOUT 30)
  add_executable(vix_engine_windows_process_arguments_tests WindowsProcessArgumentsTests.cpp)
  target_link_libraries(vix_engine_windows_process_arguments_tests PRIVATE vix::engine)
  if(MINGW)
    target_link_options(vix_engine_windows_process_arguments_tests PRIVATE -municode)
  endif()
  add_test(NAME vix_engine_windows_process_arguments_tests COMMAND vix_engine_windows_process_arguments_tests)
  set_tests_properties(vix_engine_windows_process_arguments_tests PROPERTIES TIMEOUT 30)
endif()

add_executable(vix_engine_native_test_registration_tests NativeTestRegistrationTests.cpp)
target_link_libraries(vix_engine_native_test_registration_tests PRIVATE vix::engine vix::env)
add_test(NAME vix_engine_native_test_registration_tests COMMAND vix_engine_native_test_registration_tests)

add_executable(vix_engine_native_compile_requirements_tests NativeCompileRequirementsTests.cpp)
target_link_libraries(vix_engine_native_compile_requirements_tests PRIVATE vix::engine)
add_test(NAME vix_engine_native_compile_requirements_tests COMMAND vix_engine_native_compile_requirements_tests)
set_tests_properties(vix_engine_native_compile_requirements_tests PROPERTIES TIMEOUT 120)

add_executable(vix_engine_native_features_tests NativeFeaturesTests.cpp)
target_link_libraries(vix_engine_native_features_tests PRIVATE vix::engine)
add_test(NAME vix_engine_native_features_tests COMMAND vix_engine_native_features_tests)
set_tests_properties(vix_engine_native_features_tests PROPERTIES TIMEOUT 120)

add_executable(vix_engine_native_source_selection_tests NativeSourceSelectionTests.cpp)
target_link_libraries(vix_engine_native_source_selection_tests PRIVATE vix::engine)
add_test(NAME vix_engine_native_source_selection_tests COMMAND vix_engine_native_source_selection_tests)
set_tests_properties(vix_engine_native_source_selection_tests PROPERTIES TIMEOUT 120)

add_executable(vix_engine_native_compiler_target_condition_tests NativeCompilerTargetConditionTests.cpp)
target_link_libraries(vix_engine_native_compiler_target_condition_tests PRIVATE vix::engine)
add_test(NAME vix_engine_native_compiler_target_condition_tests COMMAND vix_engine_native_compiler_target_condition_tests)
set_tests_properties(vix_engine_native_compiler_target_condition_tests PROPERTIES TIMEOUT 120)

add_executable(vix_engine_native_include_classification_tests NativeIncludeClassificationTests.cpp)
target_link_libraries(vix_engine_native_include_classification_tests PRIVATE vix::engine)
add_test(NAME vix_engine_native_include_classification_tests COMMAND vix_engine_native_include_classification_tests)
set_tests_properties(vix_engine_native_include_classification_tests PROPERTIES TIMEOUT 120)

add_executable(vix_engine_native_platform_artifact_tests NativePlatformArtifactTests.cpp)
target_link_libraries(vix_engine_native_platform_artifact_tests PRIVATE vix::engine)
add_test(NAME vix_engine_native_platform_artifact_tests COMMAND vix_engine_native_platform_artifact_tests)
set_tests_properties(vix_engine_native_platform_artifact_tests PROPERTIES TIMEOUT 180)

add_executable(vix_engine_native_artifact_uses_tests NativeArtifactUsesTests.cpp)
target_link_libraries(vix_engine_native_artifact_uses_tests PRIVATE vix::engine)
add_test(NAME vix_engine_native_artifact_uses_tests COMMAND vix_engine_native_artifact_uses_tests)
set_tests_properties(vix_engine_native_artifact_uses_tests PROPERTIES TIMEOUT 180)

add_executable(vix_engine_native_configured_header_tests NativeConfiguredHeaderTests.cpp)
target_link_libraries(vix_engine_native_configured_header_tests PRIVATE vix::engine)
add_test(NAME vix_engine_native_configured_header_tests COMMAND vix_engine_native_configured_header_tests)
set_tests_properties(vix_engine_native_configured_header_tests PROPERTIES TIMEOUT 120)

add_executable(vix_engine_native_compile_fail_tests NativeCompileFailTests.cpp)
target_link_libraries(vix_engine_native_compile_fail_tests PRIVATE vix::engine vix::env)
add_test(NAME vix_engine_native_compile_fail_tests COMMAND vix_engine_native_compile_fail_tests)
set_tests_properties(vix_engine_native_compile_fail_tests PROPERTIES TIMEOUT 120)

add_executable(vix_engine_native_verified_input_tests NativeVerifiedInputTests.cpp)
target_compile_definitions(vix_engine_native_verified_input_tests PRIVATE
  VIX_ENGINE_TEST_COMPILER="${CMAKE_CXX_COMPILER}")
target_link_libraries(vix_engine_native_verified_input_tests PRIVATE vix::engine)
add_test(NAME vix_engine_native_verified_input_tests COMMAND vix_engine_native_verified_input_tests)
set_tests_properties(vix_engine_native_verified_input_tests PROPERTIES TIMEOUT 120 RUN_SERIAL TRUE)

if(UNIX)
  add_executable(vix_engine_compiler_probe_input_namespace_tests CompilerProbeInputNamespaceTests.cpp)
  target_link_libraries(vix_engine_compiler_probe_input_namespace_tests PRIVATE vix::engine)
  add_test(NAME vix_engine_compiler_probe_input_namespace_tests COMMAND vix_engine_compiler_probe_input_namespace_tests)
  set_tests_properties(vix_engine_compiler_probe_input_namespace_tests PROPERTIES TIMEOUT 30)
  add_executable(vix_engine_runtime_directory_alias_tests RuntimeDirectoryAliasTests.cpp)
  target_link_libraries(vix_engine_runtime_directory_alias_tests PRIVATE vix::engine)
  add_test(NAME vix_engine_runtime_directory_alias_tests COMMAND vix_engine_runtime_directory_alias_tests)
  set_tests_properties(vix_engine_runtime_directory_alias_tests PROPERTIES TIMEOUT 30 RUN_SERIAL TRUE)
endif()

if(CMAKE_SYSTEM_NAME MATCHES "^(Linux|Windows|Darwin)$" AND
    CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang|MSVC")
  if(MSVC)
    set(VIX_ENGINE_PREPARED_TEST_C_COMPILER "${CMAKE_CXX_COMPILER}")
  else()
    get_filename_component(_prepared_compiler_directory "${CMAKE_CXX_COMPILER}" DIRECTORY)
    if(CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
      find_program(VIX_ENGINE_PREPARED_TEST_C_COMPILER NAMES gcc cc HINTS "${_prepared_compiler_directory}" REQUIRED)
    else()
      find_program(VIX_ENGINE_PREPARED_TEST_C_COMPILER NAMES clang cc HINTS "${_prepared_compiler_directory}" REQUIRED)
    endif()
  endif()
  add_executable(vix_engine_native_prepared_library_tests NativePreparedLibraryTests.cpp)
  target_compile_definitions(vix_engine_native_prepared_library_tests PRIVATE
    VIX_ENGINE_TEST_COMPILER="${CMAKE_CXX_COMPILER}"
    VIX_ENGINE_TEST_C_COMPILER="${VIX_ENGINE_PREPARED_TEST_C_COMPILER}")
  target_link_libraries(vix_engine_native_prepared_library_tests PRIVATE vix::engine)
  add_test(NAME vix_engine_native_prepared_library_tests COMMAND vix_engine_native_prepared_library_tests)
  set_tests_properties(vix_engine_native_prepared_library_tests PROPERTIES TIMEOUT 180 RUN_SERIAL TRUE)
  add_executable(vix_engine_native_prepared_usage_tests NativePreparedUsageTests.cpp)
  target_compile_definitions(vix_engine_native_prepared_usage_tests PRIVATE
    VIX_ENGINE_TEST_COMPILER="${CMAKE_CXX_COMPILER}"
    VIX_ENGINE_TEST_C_COMPILER="${VIX_ENGINE_PREPARED_TEST_C_COMPILER}")
  target_link_libraries(vix_engine_native_prepared_usage_tests PRIVATE vix::engine)
  add_test(NAME vix_engine_native_prepared_usage_tests COMMAND vix_engine_native_prepared_usage_tests)
  set_tests_properties(vix_engine_native_prepared_usage_tests PROPERTIES TIMEOUT 180 RUN_SERIAL TRUE)
  add_executable(vix_engine_native_dependency_build_tests NativeDependencyBuildTests.cpp)
  target_compile_definitions(vix_engine_native_dependency_build_tests PRIVATE
    VIX_ENGINE_TEST_COMPILER="${CMAKE_CXX_COMPILER}"
    VIX_ENGINE_TEST_C_COMPILER="${VIX_ENGINE_PREPARED_TEST_C_COMPILER}")
  target_link_libraries(vix_engine_native_dependency_build_tests PRIVATE vix::engine)
  add_test(NAME vix_engine_native_dependency_build_tests COMMAND vix_engine_native_dependency_build_tests)
  set_tests_properties(vix_engine_native_dependency_build_tests PROPERTIES TIMEOUT 180 RUN_SERIAL TRUE)
  add_executable(vix_engine_native_dependency_observation_tests NativeDependencyCrossTargetTests.cpp)
  target_compile_definitions(vix_engine_native_dependency_observation_tests PRIVATE
    VIX_ENGINE_TEST_COMPILER="${CMAKE_CXX_COMPILER}"
    VIX_ENGINE_TEST_C_COMPILER="${VIX_ENGINE_PREPARED_TEST_C_COMPILER}")
  target_link_libraries(vix_engine_native_dependency_observation_tests PRIVATE vix::engine)
  add_test(NAME vix_engine_native_dependency_observation_tests COMMAND vix_engine_native_dependency_observation_tests)
  set_tests_properties(vix_engine_native_dependency_observation_tests PROPERTIES TIMEOUT 180 RUN_SERIAL TRUE)
endif()

if (CMAKE_SYSTEM_NAME STREQUAL "Linux" AND CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
  target_compile_definitions(vix_engine_native_compiler_target_condition_tests PRIVATE VIX_ENGINE_TEST_COMPILER="${CMAKE_CXX_COMPILER}")
  target_compile_definitions(vix_engine_native_include_classification_tests PRIVATE VIX_ENGINE_TEST_COMPILER="${CMAKE_CXX_COMPILER}")
  target_compile_definitions(vix_engine_native_platform_artifact_tests PRIVATE VIX_ENGINE_TEST_COMPILER="${CMAKE_CXX_COMPILER}")
  find_program(VIX_ENGINE_CONDITION_CROSS_COMPILER NAMES clang++ clang++-20 clang++-19 clang++-18 clang++-17)
  if (VIX_ENGINE_CONDITION_CROSS_COMPILER)
    target_compile_definitions(vix_engine_native_compiler_target_condition_tests PRIVATE
      VIX_ENGINE_TEST_CROSS_COMPILER="${VIX_ENGINE_CONDITION_CROSS_COMPILER}")
    target_compile_definitions(vix_engine_native_artifact_uses_tests PRIVATE
      VIX_ENGINE_TEST_CROSS_COMPILER="${VIX_ENGINE_CONDITION_CROSS_COMPILER}")
  endif()
  add_executable(vix_engine_native_bootstrap_plan_tests NativeBootstrapPlanTests.cpp)
  target_compile_definitions(vix_engine_native_bootstrap_plan_tests PRIVATE VIX_ENGINE_TEST_COMPILER="${CMAKE_CXX_COMPILER}")
  target_link_libraries(vix_engine_native_bootstrap_plan_tests PRIVATE vix::engine vix::env)
  add_test(NAME vix_engine_native_bootstrap_plan_tests COMMAND vix_engine_native_bootstrap_plan_tests)
  set_tests_properties(vix_engine_native_bootstrap_plan_tests PROPERTIES TIMEOUT 60 RUN_SERIAL TRUE)
  target_compile_definitions(vix_engine_native_configured_header_tests PRIVATE
    VIX_ENGINE_TEST_COMPILER="${CMAKE_CXX_COMPILER}")
  target_compile_definitions(vix_engine_native_compile_fail_tests PRIVATE
    VIX_ENGINE_TEST_COMPILER="${CMAKE_CXX_COMPILER}")
  add_executable(vix_engine_native_sdk_prefix_identity_tests NativeSdkPrefixIdentityTests.cpp)
  target_compile_definitions(vix_engine_native_sdk_prefix_identity_tests PRIVATE
    VIX_ENGINE_TEST_COMPILER="${CMAKE_CXX_COMPILER}")
  target_link_libraries(vix_engine_native_sdk_prefix_identity_tests PRIVATE vix::engine)
  add_test(NAME vix_engine_native_sdk_prefix_identity_tests COMMAND vix_engine_native_sdk_prefix_identity_tests)
  set_tests_properties(vix_engine_native_sdk_prefix_identity_tests PROPERTIES TIMEOUT 60 RUN_SERIAL TRUE)
  add_executable(vix_engine_native_build_api_tests NativeBuildApiTests.cpp)
  target_compile_definitions(vix_engine_native_build_api_tests PRIVATE
    VIX_ENGINE_TEST_COMPILER="${CMAKE_CXX_COMPILER}")
  target_link_libraries(vix_engine_native_build_api_tests PRIVATE vix::engine)
  add_test(NAME vix_engine_native_build_api_tests COMMAND vix_engine_native_build_api_tests)
  add_executable(vix_engine_native_shared_link_inputs_tests NativeSharedLinkInputsTests.cpp)
  target_compile_definitions(vix_engine_native_shared_link_inputs_tests PRIVATE
    VIX_ENGINE_TEST_COMPILER="${CMAKE_CXX_COMPILER}")
  target_link_libraries(vix_engine_native_shared_link_inputs_tests PRIVATE vix::engine)
  add_test(NAME vix_engine_native_shared_link_inputs_tests COMMAND vix_engine_native_shared_link_inputs_tests)
  add_executable(vix_engine_native_artifact_destination_tests NativeArtifactDestinationTests.cpp)
  target_compile_definitions(vix_engine_native_artifact_destination_tests PRIVATE
    VIX_ENGINE_TEST_COMPILER="${CMAKE_CXX_COMPILER}")
  target_link_libraries(vix_engine_native_artifact_destination_tests PRIVATE vix::engine)
  add_test(NAME vix_engine_native_artifact_destination_tests COMMAND vix_engine_native_artifact_destination_tests)
  add_executable(vix_engine_native_archive_publication_tests NativeArchivePublicationTests.cpp)
  target_compile_definitions(vix_engine_native_archive_publication_tests PRIVATE
    VIX_ENGINE_TEST_COMPILER="${CMAKE_CXX_COMPILER}")
  target_link_libraries(vix_engine_native_archive_publication_tests PRIVATE vix::engine)
  add_test(NAME vix_engine_native_archive_publication_tests COMMAND vix_engine_native_archive_publication_tests)
  add_executable(vix_engine_native_sysroot_tests NativeSysrootTests.cpp)
  target_link_libraries(vix_engine_native_sysroot_tests PRIVATE vix::engine vix::env)
  target_compile_definitions(vix_engine_native_sysroot_tests PRIVATE VIX_ENGINE_TEST_COMPILER="${CMAKE_CXX_COMPILER}")
  add_test(NAME vix_engine_native_sysroot_tests COMMAND vix_engine_native_sysroot_tests)
  set_tests_properties(vix_engine_native_sysroot_tests PROPERTIES TIMEOUT 60)
  add_executable(vix_engine_native_android_toolchain_tests NativeAndroidToolchainTests.cpp)
  target_link_libraries(vix_engine_native_android_toolchain_tests PRIVATE vix::engine vix::env)
  set(VIX_ENGINE_TEST_ANDROID_TOOLCHAIN "" CACHE PATH "Installed Android NDK prebuilt toolchain for targeted native tests")
  add_executable(vix_engine_native_android_imports_tests NativeAndroidImportsTests.cpp)
  target_link_libraries(vix_engine_native_android_imports_tests PRIVATE vix::engine vix::env)
  add_executable(vix_engine_native_android_sanitizer_tests NativeAndroidSanitizerTests.cpp)
  target_link_libraries(vix_engine_native_android_sanitizer_tests PRIVATE vix::engine vix::env)
  if(VIX_ENGINE_TEST_ANDROID_TOOLCHAIN)
    add_test(NAME vix_engine_native_android_sysroot_tests COMMAND vix_engine_native_sysroot_tests "${VIX_ENGINE_TEST_ANDROID_TOOLCHAIN}")
    set_tests_properties(vix_engine_native_android_sysroot_tests PROPERTIES TIMEOUT 90)
    add_test(NAME vix_engine_native_android_imports_tests COMMAND vix_engine_native_android_imports_tests "${VIX_ENGINE_TEST_ANDROID_TOOLCHAIN}")
    set_tests_properties(vix_engine_native_android_imports_tests PROPERTIES TIMEOUT 120)
    foreach(_android_case "aarch64-linux-android21|address" "armv7a-linux-androideabi21|address,undefined"
        "i686-linux-android21|undefined" "x86_64-linux-android24|thread")
      string(REPLACE "|" ";" _android_case_args "${_android_case}")
      list(GET _android_case_args 0 _android_case_prefix)
      list(GET _android_case_args 1 _android_case_mode)
      string(REPLACE "," "_" _android_case_name "${_android_case}")
      string(REPLACE "|" "_" _android_case_name "${_android_case_name}")
      add_test(NAME "vix_engine_native_android_sanitizer_${_android_case_name}" COMMAND vix_engine_native_android_sanitizer_tests
          "${VIX_ENGINE_TEST_ANDROID_TOOLCHAIN}" "${_android_case_prefix}" "${_android_case_mode}")
      set_tests_properties("vix_engine_native_android_sanitizer_${_android_case_name}" PROPERTIES TIMEOUT 120)
    endforeach()
    foreach(_android_prefix aarch64-linux-android21 armv7a-linux-androideabi21)
      add_test(NAME "vix_engine_native_android_sanitizer_reject_${_android_prefix}" COMMAND vix_engine_native_android_sanitizer_tests
          "${VIX_ENGINE_TEST_ANDROID_TOOLCHAIN}" "${_android_prefix}" thread --expect-unsupported)
      set_tests_properties("vix_engine_native_android_sanitizer_reject_${_android_prefix}" PROPERTIES TIMEOUT 30)
    endforeach()
    foreach(_android_prefix aarch64-linux-android21 armv7a-linux-androideabi21 i686-linux-android21 x86_64-linux-android21)
      add_test(NAME vix_engine_native_android_${_android_prefix} COMMAND vix_engine_native_android_toolchain_tests "${VIX_ENGINE_TEST_ANDROID_TOOLCHAIN}" "${_android_prefix}")
      set_tests_properties(vix_engine_native_android_${_android_prefix} PROPERTIES TIMEOUT 180)
      add_test(NAME vix_engine_native_android_ipo_${_android_prefix} COMMAND vix_engine_native_android_toolchain_tests "${VIX_ENGINE_TEST_ANDROID_TOOLCHAIN}" "${_android_prefix}" --ipo)
      set_tests_properties(vix_engine_native_android_ipo_${_android_prefix} PROPERTIES TIMEOUT 180)
    endforeach()
  endif()
  add_executable(vix_engine_native_driver_link_inputs_tests NativeDriverLinkInputsTests.cpp)
  target_compile_definitions(vix_engine_native_driver_link_inputs_tests PRIVATE VIX_ENGINE_TEST_COMPILER="${CMAKE_CXX_COMPILER}" VIX_ENGINE_TEST_ARCHIVER="${CMAKE_AR}")
  target_link_libraries(vix_engine_native_driver_link_inputs_tests PRIVATE vix::engine vix::env)
  add_test(NAME vix_engine_native_driver_link_inputs_tests COMMAND vix_engine_native_driver_link_inputs_tests)
  set_tests_properties(vix_engine_native_driver_link_inputs_tests PROPERTIES TIMEOUT 60)
  add_executable(vix_engine_native_compile_scratch_tests NativeCompileScratchTests.cpp)
  target_compile_definitions(vix_engine_native_compile_scratch_tests PRIVATE VIX_ENGINE_TEST_COMPILER="${CMAKE_CXX_COMPILER}")
  target_link_libraries(vix_engine_native_compile_scratch_tests PRIVATE vix::engine vix::env)
  add_test(NAME vix_engine_native_compile_scratch_tests COMMAND vix_engine_native_compile_scratch_tests)
  set_tests_properties(vix_engine_native_compile_scratch_tests PROPERTIES TIMEOUT 60)
  add_executable(vix_engine_native_usage_propagation_tests NativeUsagePropagationTests.cpp)
  target_compile_definitions(vix_engine_native_usage_propagation_tests PRIVATE
    VIX_ENGINE_TEST_COMPILER="${CMAKE_CXX_COMPILER}")
  target_link_libraries(vix_engine_native_usage_propagation_tests PRIVATE vix::engine)
  add_test(NAME vix_engine_native_usage_propagation_tests COMMAND vix_engine_native_usage_propagation_tests)
  get_filename_component(_native_compiler_directory "${CMAKE_CXX_COMPILER}" DIRECTORY)
  if (CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
    find_program(VIX_ENGINE_TEST_C_COMPILER NAMES gcc cc HINTS "${_native_compiler_directory}" REQUIRED)
  else()
    find_program(VIX_ENGINE_TEST_C_COMPILER NAMES clang cc HINTS "${_native_compiler_directory}" REQUIRED)
  endif()
  add_executable(vix_engine_native_target_environment_tests NativeTargetEnvironmentTests.cpp)
  target_compile_definitions(vix_engine_native_target_environment_tests PRIVATE
    VIX_ENGINE_TEST_COMPILER="${CMAKE_CXX_COMPILER}"
    VIX_ENGINE_TEST_C_COMPILER="${VIX_ENGINE_TEST_C_COMPILER}")
  target_link_libraries(vix_engine_native_target_environment_tests PRIVATE vix::engine vix::env)
  add_test(NAME vix_engine_native_target_environment_tests COMMAND vix_engine_native_target_environment_tests)
  set_tests_properties(vix_engine_native_target_environment_tests PROPERTIES TIMEOUT 90)
  add_executable(vix_engine_native_logical_dependency_tests NativeLogicalDependencyPathTests.cpp)
  target_compile_definitions(vix_engine_native_logical_dependency_tests PRIVATE VIX_ENGINE_TEST_COMPILER="${CMAKE_CXX_COMPILER}")
  target_link_libraries(vix_engine_native_logical_dependency_tests PRIVATE vix::engine vix::env)
  add_test(NAME vix_engine_native_logical_dependency_tests COMMAND vix_engine_native_logical_dependency_tests)
  set_tests_properties(vix_engine_native_logical_dependency_tests PROPERTIES TIMEOUT 60)
  target_compile_definitions(vix_engine_native_features_tests PRIVATE
    VIX_ENGINE_TEST_COMPILER="${CMAKE_CXX_COMPILER}"
    VIX_ENGINE_TEST_C_COMPILER="${VIX_ENGINE_TEST_C_COMPILER}")
  target_compile_definitions(vix_engine_native_source_selection_tests PRIVATE
    VIX_ENGINE_TEST_COMPILER="${CMAKE_CXX_COMPILER}"
    VIX_ENGINE_TEST_C_COMPILER="${VIX_ENGINE_TEST_C_COMPILER}")
  target_compile_definitions(vix_engine_native_compile_requirements_tests PRIVATE
    VIX_ENGINE_TEST_COMPILER="${CMAKE_CXX_COMPILER}"
    VIX_ENGINE_TEST_C_COMPILER="${VIX_ENGINE_TEST_C_COMPILER}")
  target_compile_definitions(vix_engine_native_configured_header_tests PRIVATE
    VIX_ENGINE_TEST_C_COMPILER="${VIX_ENGINE_TEST_C_COMPILER}")
  add_executable(vix_engine_native_include_namespace_tests NativeIncludeNamespaceTests.cpp)
  target_compile_definitions(vix_engine_native_include_namespace_tests PRIVATE
    VIX_ENGINE_TEST_COMPILER="${CMAKE_CXX_COMPILER}"
    VIX_ENGINE_TEST_C_COMPILER="${VIX_ENGINE_TEST_C_COMPILER}")
  target_link_libraries(vix_engine_native_include_namespace_tests PRIVATE vix::engine vix::env)
  add_test(NAME vix_engine_native_include_namespace_tests COMMAND vix_engine_native_include_namespace_tests)
  set_tests_properties(vix_engine_native_include_namespace_tests PROPERTIES TIMEOUT 120)
  add_executable(vix_engine_native_test_artifact_arguments_tests NativeTestArtifactArgumentsTests.cpp)
  target_compile_definitions(vix_engine_native_test_artifact_arguments_tests PRIVATE VIX_ENGINE_TEST_COMPILER="${CMAKE_CXX_COMPILER}")
  target_link_libraries(vix_engine_native_test_artifact_arguments_tests PRIVATE vix::engine)
  add_test(NAME vix_engine_native_test_artifact_arguments_tests COMMAND vix_engine_native_test_artifact_arguments_tests)
  set_tests_properties(vix_engine_native_test_artifact_arguments_tests PROPERTIES TIMEOUT 120)
  add_executable(vix_engine_native_path_definition_host_tests NativePathDefinitionHostTests.cpp)
  target_compile_definitions(vix_engine_native_path_definition_host_tests PRIVATE VIX_ENGINE_TEST_COMPILER="${CMAKE_CXX_COMPILER}")
  target_link_libraries(vix_engine_native_path_definition_host_tests PRIVATE vix::engine)
  add_test(NAME vix_engine_native_path_definition_host_tests COMMAND vix_engine_native_path_definition_host_tests)
  set_tests_properties(vix_engine_native_path_definition_host_tests PROPERTIES TIMEOUT 120)
  add_executable(vix_engine_native_path_definitions_tests NativePathDefinitionsTests.cpp)
  target_compile_definitions(vix_engine_native_path_definitions_tests PRIVATE
    VIX_ENGINE_TEST_COMPILER="${CMAKE_CXX_COMPILER}"
    VIX_ENGINE_TEST_C_COMPILER="${VIX_ENGINE_TEST_C_COMPILER}")
  target_link_libraries(vix_engine_native_path_definitions_tests PRIVATE vix::engine)
  add_test(NAME vix_engine_native_path_definitions_tests COMMAND vix_engine_native_path_definitions_tests)
  set_tests_properties(vix_engine_native_path_definitions_tests PROPERTIES TIMEOUT 120)
  add_executable(vix_engine_native_assertions_tests NativeAssertionsTests.cpp)
  target_compile_definitions(vix_engine_native_assertions_tests PRIVATE
    VIX_ENGINE_TEST_COMPILER="${CMAKE_CXX_COMPILER}"
    VIX_ENGINE_TEST_C_COMPILER="${VIX_ENGINE_TEST_C_COMPILER}")
  target_link_libraries(vix_engine_native_assertions_tests PRIVATE vix::engine)
  add_test(NAME vix_engine_native_assertions_tests COMMAND vix_engine_native_assertions_tests)
  set_tests_properties(vix_engine_native_assertions_tests PROPERTIES TIMEOUT 120)
  add_executable(vix_engine_native_system_requirements_tests NativeSystemRequirementsTests.cpp)
  target_compile_definitions(vix_engine_native_artifact_uses_tests PRIVATE
    VIX_ENGINE_TEST_COMPILER="${CMAKE_CXX_COMPILER}"
    VIX_ENGINE_TEST_C_COMPILER="${VIX_ENGINE_TEST_C_COMPILER}")
  target_compile_definitions(vix_engine_native_system_requirements_tests PRIVATE
    VIX_ENGINE_TEST_COMPILER="${CMAKE_CXX_COMPILER}"
    VIX_ENGINE_TEST_C_COMPILER="${VIX_ENGINE_TEST_C_COMPILER}")
  target_link_libraries(vix_engine_native_system_requirements_tests PRIVATE vix::engine)
  add_test(NAME vix_engine_native_system_requirements_tests COMMAND vix_engine_native_system_requirements_tests)
  add_executable(vix_engine_native_ordered_uses_tests NativeOrderedUsesTests.cpp)
  target_compile_definitions(vix_engine_native_ordered_uses_tests PRIVATE
    VIX_ENGINE_TEST_COMPILER="${CMAKE_CXX_COMPILER}")
  target_link_libraries(vix_engine_native_ordered_uses_tests PRIVATE vix::engine)
  add_test(NAME vix_engine_native_ordered_uses_tests COMMAND vix_engine_native_ordered_uses_tests)
  set_tests_properties(vix_engine_native_ordered_uses_tests PROPERTIES TIMEOUT 120)
  add_executable(vix_engine_native_sdk_selection_tests NativeSdkSelectionTests.cpp)
  target_compile_definitions(vix_engine_native_sdk_selection_tests PRIVATE
    VIX_ENGINE_TEST_COMPILER="${CMAKE_CXX_COMPILER}")
  target_link_libraries(vix_engine_native_sdk_selection_tests PRIVATE vix::engine)
  add_test(NAME vix_engine_native_sdk_selection_tests COMMAND vix_engine_native_sdk_selection_tests)
  set_tests_properties(vix_engine_native_sdk_selection_tests PROPERTIES TIMEOUT 120)
  add_executable(vix_engine_native_sdk_project_tests NativeSdkProjectTests.cpp)
  target_compile_definitions(vix_engine_native_sdk_project_tests PRIVATE
    VIX_ENGINE_TEST_COMPILER="${CMAKE_CXX_COMPILER}")
  target_link_libraries(vix_engine_native_sdk_project_tests PRIVATE vix::engine)
  add_test(NAME vix_engine_native_sdk_project_tests COMMAND vix_engine_native_sdk_project_tests)
  set_tests_properties(vix_engine_native_sdk_project_tests PROPERTIES TIMEOUT 120)
  add_executable(vix_engine_native_language_requirements_tests NativeLanguageRequirementsTests.cpp)
  target_compile_definitions(vix_engine_native_language_requirements_tests PRIVATE
    VIX_ENGINE_TEST_COMPILER="${CMAKE_CXX_COMPILER}"
    VIX_ENGINE_TEST_C_COMPILER="${VIX_ENGINE_TEST_C_COMPILER}")
  target_link_libraries(vix_engine_native_language_requirements_tests PRIVATE vix::engine)
  add_test(NAME vix_engine_native_language_requirements_tests COMMAND vix_engine_native_language_requirements_tests)
  set_tests_properties(vix_engine_native_language_requirements_tests PROPERTIES TIMEOUT 120)
  if (CMAKE_HOST_SYSTEM_PROCESSOR MATCHES "^(x86_64|AMD64|amd64)$")
    find_program(VIX_ENGINE_TEST_CROSS_CXX NAMES aarch64-linux-gnu-g++)
    find_program(VIX_ENGINE_TEST_CROSS_C NAMES aarch64-linux-gnu-gcc)
    find_program(VIX_ENGINE_TEST_CROSS_AR NAMES aarch64-linux-gnu-ar)
    if (VIX_ENGINE_TEST_CROSS_CXX AND VIX_ENGINE_TEST_CROSS_C AND VIX_ENGINE_TEST_CROSS_AR)
      add_executable(vix_engine_native_cross_target_tests NativeCrossTargetTests.cpp)
      target_compile_definitions(vix_engine_native_cross_target_tests PRIVATE
        VIX_ENGINE_TEST_HOST="${CMAKE_CXX_COMPILER}"
        VIX_ENGINE_TEST_CROSS_CXX="${VIX_ENGINE_TEST_CROSS_CXX}"
        VIX_ENGINE_TEST_CROSS_C="${VIX_ENGINE_TEST_CROSS_C}"
        VIX_ENGINE_TEST_CROSS_AR="${VIX_ENGINE_TEST_CROSS_AR}")
      target_link_libraries(vix_engine_native_cross_target_tests PRIVATE vix::engine vix::env)
      add_test(NAME vix_engine_native_cross_target_tests COMMAND vix_engine_native_cross_target_tests)
      set_tests_properties(vix_engine_native_cross_target_tests PROPERTIES TIMEOUT 120)
    endif()
  endif()
  find_program(VIX_ENGINE_TEST_FOREIGN_CLANG NAMES clang++-19 clang++-18 clang++-17 clang++)
  if(VIX_ENGINE_TEST_FOREIGN_CLANG)
    add_executable(vix_engine_native_foreign_emission_tests NativeForeignEmissionTests.cpp)
    target_compile_definitions(vix_engine_native_foreign_emission_tests PRIVATE VIX_ENGINE_TEST_FOREIGN_CLANG="${VIX_ENGINE_TEST_FOREIGN_CLANG}")
    target_link_libraries(vix_engine_native_foreign_emission_tests PRIVATE vix::engine vix::env)
    add_test(NAME vix_engine_native_foreign_emission_tests COMMAND vix_engine_native_foreign_emission_tests)
    set_tests_properties(vix_engine_native_foreign_emission_tests PROPERTIES TIMEOUT 180)
  endif()
  add_executable(vix_engine_native_compiler_content_tests NativeCompilerContentTests.cpp)
  target_compile_definitions(vix_engine_native_compiler_content_tests PRIVATE VIX_ENGINE_TEST_COMPILER="${CMAKE_CXX_COMPILER}")
  target_link_libraries(vix_engine_native_compiler_content_tests PRIVATE vix::engine)
  add_test(NAME vix_engine_native_compiler_content_tests COMMAND vix_engine_native_compiler_content_tests)
  set_tests_properties(vix_engine_native_compiler_content_tests PROPERTIES TIMEOUT 60)
  add_executable(vix_engine_native_toolchain_probe_tests NativeToolchainProbeTests.cpp)
  target_compile_definitions(vix_engine_native_toolchain_probe_tests PRIVATE VIX_ENGINE_TEST_COMPILER="${CMAKE_CXX_COMPILER}")
  target_link_libraries(vix_engine_native_toolchain_probe_tests PRIVATE vix::engine vix::env)
  add_test(NAME vix_engine_native_toolchain_probe_tests COMMAND vix_engine_native_toolchain_probe_tests)
  set_tests_properties(vix_engine_native_toolchain_probe_tests PROPERTIES TIMEOUT 30)
  add_executable(vix_engine_native_wrapper_macro_tests NativeWrapperMacroTests.cpp)
  target_compile_definitions(vix_engine_native_wrapper_macro_tests PRIVATE VIX_ENGINE_TEST_COMPILER="${CMAKE_CXX_COMPILER}")
  target_link_libraries(vix_engine_native_wrapper_macro_tests PRIVATE vix::engine vix::env)
  add_test(NAME vix_engine_native_wrapper_macro_tests COMMAND vix_engine_native_wrapper_macro_tests)
  set_tests_properties(vix_engine_native_wrapper_macro_tests PROPERTIES TIMEOUT 60)
  add_executable(vix_engine_tool_identity_tests ToolIdentityTests.cpp)
  target_link_libraries(vix_engine_tool_identity_tests PRIVATE vix::engine vix::env)
  if(VIX_ENGINE_TEST_FOREIGN_CLANG)
    target_compile_definitions(vix_engine_tool_identity_tests PRIVATE VIX_ENGINE_TEST_FOREIGN_CLANG="${VIX_ENGINE_TEST_FOREIGN_CLANG}")
  endif()
  find_program(VIX_ENGINE_TEST_ID_CXX NAMES g++)
  find_program(VIX_ENGINE_TEST_ID_LD NAMES ld)
  find_program(VIX_ENGINE_TEST_ID_AR NAMES ar)
  if (VIX_ENGINE_TEST_ID_CXX AND VIX_ENGINE_TEST_ID_LD)
    target_compile_definitions(vix_engine_tool_identity_tests PRIVATE
      VIX_ENGINE_TEST_ID_CXX="${VIX_ENGINE_TEST_ID_CXX}"
      VIX_ENGINE_TEST_ID_LD="${VIX_ENGINE_TEST_ID_LD}")
  endif()
  if (VIX_ENGINE_TEST_ID_AR)
    target_compile_definitions(vix_engine_tool_identity_tests PRIVATE VIX_ENGINE_TEST_ID_AR="${VIX_ENGINE_TEST_ID_AR}")
  endif()
  add_test(NAME vix_engine_tool_identity_tests COMMAND vix_engine_tool_identity_tests)
  set_tests_properties(vix_engine_tool_identity_tests PROPERTIES TIMEOUT 60)
  add_executable(vix_engine_executable_lookup_tests ExecutableLookupTests.cpp)
  target_link_libraries(vix_engine_executable_lookup_tests PRIVATE vix::engine vix::env)
  add_test(NAME vix_engine_executable_lookup_tests COMMAND vix_engine_executable_lookup_tests)
  add_executable(vix_engine_native_ipo_tests NativeInterproceduralOptimizationTests.cpp)
  target_compile_definitions(vix_engine_native_ipo_tests PRIVATE
    VIX_ENGINE_TEST_COMPILER="${CMAKE_CXX_COMPILER}"
    VIX_ENGINE_TEST_ARCHIVER="${CMAKE_CXX_COMPILER_AR}"
    VIX_ENGINE_TEST_C_COMPILER="${VIX_ENGINE_TEST_C_COMPILER}")
  target_link_libraries(vix_engine_native_ipo_tests PRIVATE vix::engine vix::env)
  add_test(NAME vix_engine_native_ipo_tests COMMAND vix_engine_native_ipo_tests)
  set_tests_properties(vix_engine_native_ipo_tests PROPERTIES TIMEOUT 120)
  add_executable(vix_engine_native_link_options_tests NativeLinkOptionsTests.cpp)
  target_link_libraries(vix_engine_native_link_options_tests PRIVATE vix::engine)
  add_test(NAME vix_engine_native_link_options_tests COMMAND vix_engine_native_link_options_tests)
  add_executable(vix_engine_native_c_build_tests NativeCBuildTests.cpp)
  target_compile_definitions(vix_engine_native_c_build_tests PRIVATE
    VIX_ENGINE_TEST_COMPILER="${CMAKE_CXX_COMPILER}"
    VIX_ENGINE_TEST_C_COMPILER="${VIX_ENGINE_TEST_C_COMPILER}")
  target_link_libraries(vix_engine_native_c_build_tests PRIVATE vix::engine)
  add_test(NAME vix_engine_native_c_build_tests COMMAND vix_engine_native_c_build_tests)
  add_executable(vix_engine_native_imported_artifact_ownership_tests NativeImportedArtifactOwnershipTests.cpp)
  target_compile_definitions(vix_engine_native_imported_artifact_ownership_tests PRIVATE
    VIX_ENGINE_TEST_COMPILER="${CMAKE_CXX_COMPILER}"
    VIX_ENGINE_TEST_C_COMPILER="${VIX_ENGINE_TEST_C_COMPILER}")
  target_link_libraries(vix_engine_native_imported_artifact_ownership_tests PRIVATE vix::engine)
  add_test(NAME vix_engine_native_imported_artifact_ownership_tests COMMAND vix_engine_native_imported_artifact_ownership_tests)
  add_executable(vix_engine_native_imported_archive_policy_tests NativeImportedArchivePolicyTests.cpp)
  target_compile_definitions(vix_engine_native_imported_archive_policy_tests PRIVATE
    VIX_ENGINE_TEST_C_COMPILER="${VIX_ENGINE_TEST_C_COMPILER}")
  target_link_libraries(vix_engine_native_imported_archive_policy_tests PRIVATE vix::engine)
  add_test(NAME vix_engine_native_imported_archive_policy_tests COMMAND vix_engine_native_imported_archive_policy_tests)
  add_executable(vix_engine_native_imported_shared_library_tests NativeImportedSharedLibraryTests.cpp)
  target_compile_definitions(vix_engine_native_imported_shared_library_tests PRIVATE VIX_ENGINE_TEST_COMPILER="${CMAKE_CXX_COMPILER}")
  target_link_libraries(vix_engine_native_imported_shared_library_tests PRIVATE vix::engine)
  add_test(NAME vix_engine_native_imported_shared_library_tests COMMAND vix_engine_native_imported_shared_library_tests)
  set_tests_properties(vix_engine_native_imported_shared_library_tests PROPERTIES TIMEOUT 120)
  add_executable(vix_engine_native_imported_library_build_tests NativeImportedLibraryBuildTests.cpp)
  target_compile_definitions(vix_engine_native_imported_library_build_tests PRIVATE
    VIX_ENGINE_TEST_COMPILER="${CMAKE_CXX_COMPILER}"
    VIX_ENGINE_TEST_C_COMPILER="${VIX_ENGINE_TEST_C_COMPILER}")
  target_link_libraries(vix_engine_native_imported_library_build_tests PRIVATE vix::engine)
  add_test(NAME vix_engine_native_imported_library_build_tests COMMAND vix_engine_native_imported_library_build_tests)
  add_executable(vix_engine_native_workspace_build_tests NativeWorkspaceBuildTests.cpp)
  target_compile_definitions(vix_engine_native_workspace_build_tests PRIVATE
    VIX_ENGINE_TEST_COMPILER="${CMAKE_CXX_COMPILER}"
    VIX_ENGINE_TEST_C_COMPILER="${VIX_ENGINE_TEST_C_COMPILER}")
  target_link_libraries(vix_engine_native_workspace_build_tests PRIVATE vix::engine)
  add_test(NAME vix_engine_native_workspace_build_tests COMMAND vix_engine_native_workspace_build_tests)
endif()

add_executable(vix_engine_native_workspace_tests NativeWorkspaceTests.cpp)
target_link_libraries(vix_engine_native_workspace_tests PRIVATE vix::engine)
add_test(NAME vix_engine_native_workspace_tests COMMAND vix_engine_native_workspace_tests)

add_executable(vix_engine_native_manifest_tests NativeManifestTests.cpp)
target_link_libraries(vix_engine_native_manifest_tests PRIVATE vix::engine)
add_test(NAME vix_engine_native_manifest_tests COMMAND vix_engine_native_manifest_tests)

add_executable(vix_engine_native_validation_tests NativeValidationTests.cpp)
target_link_libraries(vix_engine_native_validation_tests PRIVATE vix::engine)
add_test(NAME vix_engine_native_validation_tests COMMAND vix_engine_native_validation_tests)

add_executable(vix_engine_native_build_state_tests NativeBuildStateTests.cpp)
target_link_libraries(vix_engine_native_build_state_tests PRIVATE vix::engine)
add_test(NAME vix_engine_native_build_state_tests COMMAND vix_engine_native_build_state_tests)

add_executable(vix_engine_native_toolchain_target_tests NativeToolchainTargetTests.cpp)
target_link_libraries(vix_engine_native_toolchain_target_tests PRIVATE vix::engine)
add_test(NAME vix_engine_native_toolchain_target_tests COMMAND vix_engine_native_toolchain_target_tests)
add_executable(vix_engine_native_platform_environment_tests NativePlatformEnvironmentTests.cpp)
target_link_libraries(vix_engine_native_platform_environment_tests PRIVATE vix::engine vix::env)
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
  target_compile_definitions(vix_engine_native_platform_environment_tests PRIVATE VIX_ENGINE_TEST_COMPILER="${CMAKE_CXX_COMPILER}")
endif()
add_test(NAME vix_engine_native_platform_environment_tests COMMAND vix_engine_native_platform_environment_tests)

add_executable(vix_engine_native_target_resolution_tests NativeTargetResolutionTests.cpp)
target_link_libraries(vix_engine_native_target_resolution_tests PRIVATE vix::engine)
add_test(NAME vix_engine_native_target_resolution_tests
  COMMAND vix_engine_native_target_resolution_tests)

add_executable(vix_engine_compilation_policy_tests CompilationPolicyTests.cpp)
target_link_libraries(vix_engine_compilation_policy_tests PRIVATE vix::engine)
add_test(NAME vix_engine_compilation_policy_tests
  COMMAND vix_engine_compilation_policy_tests)

add_executable(vix_engine_msvc_dependency_file_tests MsvcDependencyFileTests.cpp)
target_link_libraries(vix_engine_msvc_dependency_file_tests PRIVATE vix::engine vix::env)
add_test(NAME vix_engine_msvc_dependency_file_tests COMMAND vix_engine_msvc_dependency_file_tests)
set_tests_properties(vix_engine_msvc_dependency_file_tests PROPERTIES TIMEOUT 30)

add_executable(vix_engine_apple_text_stub_tests AppleTextStubTests.cpp)
target_link_libraries(vix_engine_apple_text_stub_tests PRIVATE vix::engine)
add_test(NAME vix_engine_apple_text_stub_tests COMMAND vix_engine_apple_text_stub_tests)
set_tests_properties(vix_engine_apple_text_stub_tests PROPERTIES TIMEOUT 30)

add_executable(vix_engine_native_artifact_info_tests NativeArtifactInfoTests.cpp)
target_link_libraries(vix_engine_native_artifact_info_tests PRIVATE vix::engine vix::env)
if(CMAKE_SYSTEM_NAME STREQUAL "Linux" AND CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
  target_compile_definitions(vix_engine_native_artifact_info_tests PRIVATE VIX_TEST_ARTIFACT_COMPILER="${CMAKE_CXX_COMPILER}")
endif()
if(VIX_ENGINE_TEST_FOREIGN_CLANG)
  target_compile_definitions(vix_engine_native_artifact_info_tests PRIVATE VIX_TEST_ARTIFACT_WASM_COMPILER="${VIX_ENGINE_TEST_FOREIGN_CLANG}")
  find_program(VIX_ENGINE_TEST_COFF_LINKER NAMES lld-link lld-link-19 lld-link-18)
  find_program(VIX_ENGINE_TEST_COFF_ARCHIVER NAMES llvm-lib llvm-lib-19 llvm-lib-18)
  if(VIX_ENGINE_TEST_COFF_LINKER AND VIX_ENGINE_TEST_COFF_ARCHIVER)
    target_compile_definitions(vix_engine_native_link_input_execution_tests PRIVATE
      VIX_TEST_LINK_INPUT_COMPILER="${VIX_ENGINE_TEST_FOREIGN_CLANG}"
      VIX_TEST_LINK_INPUT_LINKER="${VIX_ENGINE_TEST_COFF_LINKER}")
    target_compile_definitions(vix_engine_msvc_link_command_tests PRIVATE
      VIX_TEST_LINK_COFF_COMPILER="${VIX_ENGINE_TEST_FOREIGN_CLANG}"
      VIX_TEST_LINK_COFF_TOOL="${VIX_ENGINE_TEST_COFF_LINKER}")
    target_compile_definitions(vix_engine_native_archive_command_tests PRIVATE
      VIX_TEST_ARCHIVE_COFF_COMPILER="${VIX_ENGINE_TEST_FOREIGN_CLANG}"
      VIX_TEST_ARCHIVE_COFF_TOOL="${VIX_ENGINE_TEST_COFF_ARCHIVER}")
    target_compile_definitions(vix_engine_native_artifact_info_tests PRIVATE
      VIX_TEST_ARTIFACT_COFF_COMPILER="${VIX_ENGINE_TEST_FOREIGN_CLANG}"
      VIX_TEST_ARTIFACT_COFF_LINKER="${VIX_ENGINE_TEST_COFF_LINKER}"
      VIX_TEST_ARTIFACT_COFF_ARCHIVER="${VIX_ENGINE_TEST_COFF_ARCHIVER}")
  endif()
  if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    find_program(VIX_ENGINE_TEST_APPLE_LINKER NAMES ld64.lld lld lld-19 lld-18)
    find_program(VIX_ENGINE_TEST_APPLE_ARCHIVER NAMES llvm-ar llvm-ar-19 llvm-ar-18)
    if(VIX_ENGINE_TEST_APPLE_LINKER AND VIX_ENGINE_TEST_APPLE_ARCHIVER)
      add_executable(vix_engine_native_apple_build_tests NativeAppleBuildTests.cpp)
      target_link_libraries(vix_engine_native_apple_build_tests PRIVATE vix::engine vix::env)
      target_compile_definitions(vix_engine_native_apple_build_tests PRIVATE VIX_ENGINE_TEST_APPLE_COMPILER="${VIX_ENGINE_TEST_FOREIGN_CLANG}"
        VIX_ENGINE_TEST_APPLE_LINKER="${VIX_ENGINE_TEST_APPLE_LINKER}" VIX_ENGINE_TEST_APPLE_ARCHIVER="${VIX_ENGINE_TEST_APPLE_ARCHIVER}")
      add_test(NAME vix_engine_native_apple_build_tests COMMAND vix_engine_native_apple_build_tests)
      set_tests_properties(vix_engine_native_apple_build_tests PROPERTIES TIMEOUT 90)
      add_test(NAME vix_engine_native_apple_imports_tests COMMAND vix_engine_native_apple_build_tests)
      set_tests_properties(vix_engine_native_apple_imports_tests PROPERTIES TIMEOUT 90 ENVIRONMENT "VIX_ENGINE_TEST_APPLE_CASE=imports")
    endif()
  endif()
  find_program(VIX_ENGINE_TEST_WASM_LINKER NAMES wasm-ld wasm-ld-19 wasm-ld-18)
  if(VIX_ENGINE_TEST_WASM_LINKER)
    target_compile_definitions(vix_engine_native_artifact_info_tests PRIVATE VIX_TEST_ARTIFACT_WASM_LINKER="${VIX_ENGINE_TEST_WASM_LINKER}")
    if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
      find_program(VIX_ENGINE_TEST_WASI_ARCHIVER NAMES llvm-ar llvm-ar-19 llvm-ar-18)
      if(VIX_ENGINE_TEST_WASI_ARCHIVER)
        add_executable(vix_engine_native_wasi_build_tests NativeWasiBuildTests.cpp)
        target_link_libraries(vix_engine_native_wasi_build_tests PRIVATE vix::engine vix::env)
        target_compile_definitions(vix_engine_native_wasi_build_tests PRIVATE VIX_ENGINE_TEST_WASI_COMPILER="${VIX_ENGINE_TEST_FOREIGN_CLANG}"
          VIX_ENGINE_TEST_WASI_LINKER="${VIX_ENGINE_TEST_WASM_LINKER}" VIX_ENGINE_TEST_WASI_ARCHIVER="${VIX_ENGINE_TEST_WASI_ARCHIVER}")
        add_test(NAME vix_engine_native_wasi_build_tests COMMAND vix_engine_native_wasi_build_tests)
        set_tests_properties(vix_engine_native_wasi_build_tests PROPERTIES TIMEOUT 90)
      endif()
    endif()
  endif()
endif()
add_test(NAME vix_engine_native_artifact_info_tests COMMAND vix_engine_native_artifact_info_tests)
set_tests_properties(vix_engine_native_artifact_info_tests PROPERTIES TIMEOUT 60)
add_executable(vix_engine_native_apple_platform_tests NativeApplePlatformTests.cpp)
target_link_libraries(vix_engine_native_apple_platform_tests PRIVATE vix::engine)
if (VIX_ENGINE_TEST_FOREIGN_CLANG)
  target_compile_definitions(vix_engine_native_apple_platform_tests PRIVATE VIX_ENGINE_TEST_APPLE_CLANG="${VIX_ENGINE_TEST_FOREIGN_CLANG}")
elseif (CMAKE_CXX_COMPILER_ID STREQUAL "AppleClang")
  target_compile_definitions(vix_engine_native_apple_platform_tests PRIVATE VIX_ENGINE_TEST_APPLE_CLANG="${CMAKE_CXX_COMPILER}")
endif()
add_test(NAME vix_engine_native_apple_platform_tests COMMAND vix_engine_native_apple_platform_tests)
set_tests_properties(vix_engine_native_apple_platform_tests PROPERTIES TIMEOUT 30)

add_executable(vix_engine_dependency_file_tests DependencyFileTests.cpp)
target_link_libraries(vix_engine_dependency_file_tests PRIVATE vix::engine)
add_test(NAME vix_engine_dependency_file_tests
  COMMAND vix_engine_dependency_file_tests)

add_executable(vix_engine_bootstrap_wire_tests BootstrapWireTests.cpp)
target_link_libraries(vix_engine_bootstrap_wire_tests PRIVATE vix::engine)
add_test(NAME vix_engine_bootstrap_wire_tests COMMAND vix_engine_bootstrap_wire_tests)
set_tests_properties(vix_engine_bootstrap_wire_tests PROPERTIES TIMEOUT 30)

add_executable(vix_engine_bootstrap_recipe_tests BootstrapRecipeTests.cpp)
target_link_libraries(vix_engine_bootstrap_recipe_tests PRIVATE vix::engine Threads::Threads)
add_test(NAME vix_engine_bootstrap_recipe_tests COMMAND vix_engine_bootstrap_recipe_tests)
set_tests_properties(vix_engine_bootstrap_recipe_tests PROPERTIES TIMEOUT 30)

add_executable(vix_engine_compiler_include_search_tests CompilerIncludeSearchTests.cpp)
add_test(NAME vix_engine_compiler_include_search_tests COMMAND vix_engine_compiler_include_search_tests)
set_tests_properties(vix_engine_compiler_include_search_tests PROPERTIES TIMEOUT 15)

add_executable(vix_engine_execution_tests EngineExecutionTests.cpp)
target_link_libraries(vix_engine_execution_tests PRIVATE vix::engine)
add_test(NAME vix_engine_execution_tests COMMAND vix_engine_execution_tests)

add_executable(vix_engine_parser_tests
  ParserTests.cpp
)
target_link_libraries(vix_engine_parser_tests PRIVATE vix::engine)
add_test(NAME vix_engine_parser_tests COMMAND vix_engine_parser_tests)

add_executable(vix_engine_ninja_tests
  NinjaTests.cpp
)
target_link_libraries(vix_engine_ninja_tests PRIVATE vix::engine)
add_test(NAME vix_engine_ninja_tests COMMAND vix_engine_ninja_tests)

add_executable(vix_engine_graph_tests
  GraphTests.cpp
)
target_link_libraries(vix_engine_graph_tests PRIVATE vix::engine)
add_test(NAME vix_engine_graph_tests COMMAND vix_engine_graph_tests)

add_executable(vix_engine_scheduler_tests
  SchedulerTests.cpp
)
target_link_libraries(vix_engine_scheduler_tests PRIVATE vix::engine)
add_test(NAME vix_engine_scheduler_tests COMMAND vix_engine_scheduler_tests)

add_executable(vix_engine_process_tests
  ProcessTests.cpp
)
target_link_libraries(vix_engine_process_tests PRIVATE vix::engine)
add_test(NAME vix_engine_process_tests COMMAND vix_engine_process_tests)

add_executable(vix_engine_process_observation_tests
  ProcessObservationTests.cpp
)
target_link_libraries(vix_engine_process_observation_tests PRIVATE vix::engine)
add_test(NAME vix_engine_process_observation_tests
  COMMAND vix_engine_process_observation_tests)

add_executable(vix_engine_process_deadline_tests ProcessDeadlineTests.cpp)
target_link_libraries(vix_engine_process_deadline_tests PRIVATE vix::engine)
add_test(NAME vix_engine_process_deadline_tests COMMAND vix_engine_process_deadline_tests)
set_tests_properties(vix_engine_process_deadline_tests PROPERTIES TIMEOUT 20)

add_executable(vix_engine_task_outcome_tests EngineTaskOutcomeTests.cpp)
add_executable(vix_engine_native_test_policies_tests NativeTestPoliciesTests.cpp)
target_link_libraries(vix_engine_native_test_policies_tests PRIVATE vix::engine)
add_test(NAME vix_engine_native_test_policies_tests COMMAND vix_engine_native_test_policies_tests)
set_tests_properties(vix_engine_native_test_policies_tests PROPERTIES TIMEOUT 30)
target_link_libraries(vix_engine_task_outcome_tests PRIVATE vix::engine)
add_test(NAME vix_engine_task_outcome_tests COMMAND vix_engine_task_outcome_tests)
set_tests_properties(vix_engine_task_outcome_tests PROPERTIES TIMEOUT 30)
add_executable(vix_engine_task_graph_tests EngineTaskGraphTests.cpp)
target_link_libraries(vix_engine_task_graph_tests PRIVATE vix::engine)
add_test(NAME vix_engine_task_graph_tests COMMAND vix_engine_task_graph_tests)
set_tests_properties(vix_engine_task_graph_tests PROPERTIES TIMEOUT 30)

add_executable(vix_engine_object_cache_tests
  ObjectCacheTests.cpp
)
target_link_libraries(vix_engine_object_cache_tests PRIVATE vix::engine)
add_test(NAME vix_engine_object_cache_tests COMMAND vix_engine_object_cache_tests)

add_executable(vix_engine_graph_executor_tests
  GraphExecutorTests.cpp
)
target_link_libraries(vix_engine_graph_executor_tests PRIVATE vix::engine)
add_test(NAME vix_engine_graph_executor_tests COMMAND vix_engine_graph_executor_tests)

add_executable(vix_engine_artifact_cache_tests
  ArtifactCacheTests.cpp
)
target_link_libraries(vix_engine_artifact_cache_tests PRIVATE vix::engine)
add_test(NAME vix_engine_artifact_cache_tests COMMAND vix_engine_artifact_cache_tests)

add_executable(vix_engine_execution_plan_tests
  ExecutionPlanTests.cpp
)
target_link_libraries(vix_engine_execution_plan_tests PRIVATE vix::engine)
add_test(NAME vix_engine_execution_plan_tests COMMAND vix_engine_execution_plan_tests)

add_executable(vix_engine_build_tools_tests
  BuildToolsTests.cpp
)
target_link_libraries(vix_engine_build_tools_tests PRIVATE vix::engine)
add_test(NAME vix_engine_build_tools_tests COMMAND vix_engine_build_tools_tests)

add_executable(vix_engine_toolchain_tests
  ToolchainTests.cpp
)
target_link_libraries(vix_engine_toolchain_tests PRIVATE vix::engine)
add_test(NAME vix_engine_toolchain_tests COMMAND vix_engine_toolchain_tests)

add_executable(vix_engine_cmake_configuration_tests
  CMakeConfigurationTests.cpp
)
target_link_libraries(vix_engine_cmake_configuration_tests PRIVATE vix::engine)
add_test(NAME vix_engine_cmake_configuration_tests COMMAND vix_engine_cmake_configuration_tests)

foreach(_environment_test vix_engine_build_tools_tests vix_engine_toolchain_tests vix_engine_cmake_configuration_tests)
  target_link_libraries(${_environment_test} PRIVATE vix::env)
endforeach()
add_executable(vix_engine_cache_environment_tests CacheEnvironmentTests.cpp)
target_link_libraries(vix_engine_cache_environment_tests PRIVATE vix::engine vix::env)
add_test(NAME vix_engine_cache_environment_tests COMMAND vix_engine_cache_environment_tests)


add_executable(vix_engine_execution_planning_tests
  ExecutionPlanningTests.cpp
)
target_link_libraries(vix_engine_execution_planning_tests PRIVATE vix::engine)
add_test(NAME vix_engine_execution_planning_tests COMMAND vix_engine_execution_planning_tests)

add_executable(vix_engine_configuration_signature_tests
  ConfigurationSignatureTests.cpp
)
target_link_libraries(vix_engine_configuration_signature_tests PRIVATE vix::engine)
add_test(NAME vix_engine_configuration_signature_tests COMMAND vix_engine_configuration_signature_tests)

add_executable(vix_engine_configuration_persistence_tests
  ConfigurationPersistenceTests.cpp
)
target_link_libraries(vix_engine_configuration_persistence_tests PRIVATE vix::engine)
add_test(NAME vix_engine_configuration_persistence_tests COMMAND vix_engine_configuration_persistence_tests)

add_executable(vix_engine_configure_decision_tests
  ConfigureDecisionTests.cpp
)
target_link_libraries(vix_engine_configure_decision_tests PRIVATE vix::engine)
add_test(NAME vix_engine_configure_decision_tests COMMAND vix_engine_configure_decision_tests)

add_executable(vix_engine_watch_tests
  WatchTests.cpp
)
target_link_libraries(vix_engine_watch_tests PRIVATE vix::engine)
add_test(NAME vix_engine_watch_tests COMMAND vix_engine_watch_tests)

add_executable(vix_engine_graph_invalidation_tests
  GraphInvalidationTests.cpp
)
target_link_libraries(vix_engine_graph_invalidation_tests PRIVATE vix::engine)
add_test(NAME vix_engine_graph_invalidation_tests COMMAND vix_engine_graph_invalidation_tests)

# A real external generator; it links the environment foundation, never Engine.
add_executable(vix_engine_generation_fixture GeneratedFilesFixture.cpp)
target_link_libraries(vix_engine_generation_fixture PRIVATE vix::env)

add_executable(vix_engine_generated_files_tests GeneratedFilesTests.cpp)
target_link_libraries(vix_engine_generated_files_tests PRIVATE vix::engine vix::env)
add_test(NAME vix_engine_generated_files_tests COMMAND vix_engine_generated_files_tests)
set_tests_properties(vix_engine_generated_files_tests PROPERTIES TIMEOUT 60)

add_executable(vix_engine_native_generation_contract_tests NativeGenerationContractTests.cpp)
target_link_libraries(vix_engine_native_generation_contract_tests PRIVATE vix::engine)
add_test(NAME vix_engine_native_generation_contract_tests COMMAND vix_engine_native_generation_contract_tests)

add_executable(vix_engine_native_generation_build_tests NativeGenerationBuildTests.cpp)
target_link_libraries(vix_engine_native_generation_build_tests PRIVATE vix::engine)
target_compile_definitions(vix_engine_native_generation_build_tests PRIVATE VIX_ENGINE_TEST_COMPILER="${CMAKE_CXX_COMPILER}")
add_test(NAME vix_engine_native_generation_build_tests COMMAND vix_engine_native_generation_build_tests)
set_tests_properties(vix_engine_native_generation_build_tests PROPERTIES TIMEOUT 60)

add_executable(vix_engine_native_host_tool_tests NativeHostToolTests.cpp)
target_link_libraries(vix_engine_native_host_tool_tests PRIVATE vix::engine vix::env)
target_compile_definitions(vix_engine_native_host_tool_tests PRIVATE VIX_ENGINE_TEST_COMPILER="${CMAKE_CXX_COMPILER}")
add_test(NAME vix_engine_native_host_tool_tests COMMAND vix_engine_native_host_tool_tests)
set_tests_properties(vix_engine_native_host_tool_tests PROPERTIES TIMEOUT 60)

foreach(_generation_test vix_engine_generated_files_tests vix_engine_native_generation_build_tests vix_engine_native_host_tool_tests)
  target_compile_definitions(${_generation_test} PRIVATE VIX_ENGINE_TEST_GENERATOR="$<TARGET_FILE:vix_engine_generation_fixture>")
  add_dependencies(${_generation_test} vix_engine_generation_fixture)
endforeach()

add_executable(vix_engine_native_artifact_emission_tests NativeArtifactEmissionTests.cpp)
target_link_libraries(vix_engine_native_artifact_emission_tests PRIVATE vix::engine vix::env)
target_compile_definitions(vix_engine_native_artifact_emission_tests PRIVATE VIX_ENGINE_TEST_COMPILER="${CMAKE_CXX_COMPILER}")
add_test(NAME vix_engine_native_artifact_emission_tests COMMAND vix_engine_native_artifact_emission_tests)
set_tests_properties(vix_engine_native_artifact_emission_tests PROPERTIES TIMEOUT 120)

add_executable(vix_engine_native_link_map_tests NativeLinkMapTests.cpp)
target_link_libraries(vix_engine_native_link_map_tests PRIVATE vix::engine)
target_compile_definitions(vix_engine_native_link_map_tests PRIVATE VIX_ENGINE_TEST_COMPILER="${CMAKE_CXX_COMPILER}")
add_test(NAME vix_engine_native_link_map_tests COMMAND vix_engine_native_link_map_tests)
set_tests_properties(vix_engine_native_link_map_tests PROPERTIES TIMEOUT 120)

add_executable(vix_engine_native_disassembly_tests NativeDisassemblyTests.cpp)
target_link_libraries(vix_engine_native_disassembly_tests PRIVATE vix::engine vix::env)
target_compile_definitions(vix_engine_native_disassembly_tests PRIVATE VIX_ENGINE_TEST_COMPILER="${CMAKE_CXX_COMPILER}")
add_test(NAME vix_engine_native_disassembly_tests COMMAND vix_engine_native_disassembly_tests)
set_tests_properties(vix_engine_native_disassembly_tests PROPERTIES TIMEOUT 120)

if(CMAKE_SYSTEM_NAME STREQUAL "Linux" AND CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
  add_executable(vix_engine_native_object_disassembly_tests NativeObjectDisassemblyTests.cpp)
  target_link_libraries(vix_engine_native_object_disassembly_tests PRIVATE vix::engine vix::env)
  target_compile_definitions(vix_engine_native_object_disassembly_tests PRIVATE VIX_ENGINE_TEST_COMPILER="${CMAKE_CXX_COMPILER}")
  add_test(NAME vix_engine_native_object_disassembly_tests COMMAND vix_engine_native_object_disassembly_tests)
  set_tests_properties(vix_engine_native_object_disassembly_tests PROPERTIES TIMEOUT 60)
endif()

add_executable(vix_engine_native_platform_requirements_tests NativePlatformRequirementsTests.cpp)
target_link_libraries(vix_engine_native_platform_requirements_tests PRIVATE vix::engine)
target_compile_definitions(vix_engine_native_platform_requirements_tests PRIVATE VIX_ENGINE_TEST_COMPILER="${CMAKE_CXX_COMPILER}")
add_test(NAME vix_engine_native_platform_requirements_tests COMMAND vix_engine_native_platform_requirements_tests)
set_tests_properties(vix_engine_native_platform_requirements_tests PROPERTIES TIMEOUT 120)

add_executable(vix_engine_portable_elf_dynamic_info_tests PortableElfDynamicInfoTests.cpp)
target_link_libraries(vix_engine_portable_elf_dynamic_info_tests PRIVATE vix::engine)
add_test(NAME vix_engine_portable_elf_dynamic_info_tests COMMAND vix_engine_portable_elf_dynamic_info_tests)

if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
  add_executable(vix_engine_elf_dynamic_info_tests ElfDynamicInfoTests.cpp)
  target_link_libraries(vix_engine_elf_dynamic_info_tests PRIVATE vix::engine)
  add_test(NAME vix_engine_elf_dynamic_info_tests COMMAND vix_engine_elf_dynamic_info_tests)
endif()

if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
  add_executable(vix_engine_native_artifact_naming_tests NativeArtifactNamingTests.cpp)
  target_link_libraries(vix_engine_native_artifact_naming_tests PRIVATE vix::engine)
  target_compile_definitions(vix_engine_native_artifact_naming_tests PRIVATE VIX_ENGINE_TEST_COMPILER="${CMAKE_CXX_COMPILER}")
  add_test(NAME vix_engine_native_artifact_naming_tests COMMAND vix_engine_native_artifact_naming_tests)
  set_tests_properties(vix_engine_native_artifact_naming_tests PROPERTIES TIMEOUT 120)
endif()

# Keep assertion-based regression checks active in optimized test builds.
get_property(_engine_test_targets DIRECTORY PROPERTY BUILDSYSTEM_TARGETS)
foreach(_target IN LISTS _engine_test_targets)
  if(_target MATCHES "^vix_engine_.*_tests$")
    if(MSVC)
      target_compile_options(${_target} PRIVATE
        "/FI${CMAKE_CURRENT_SOURCE_DIR}/AssertionsEnabled.hpp")
    else()
      target_compile_options(${_target} PRIVATE -UNDEBUG)
    endif()
  endif()
endforeach()

add_executable(vix_engine_msvc_argument_file_tests MsvcArgumentFileTests.cpp)
target_link_libraries(vix_engine_msvc_argument_file_tests PRIVATE vix::engine)
if(MINGW)
  target_link_options(vix_engine_msvc_argument_file_tests PRIVATE -municode)
endif()
add_test(NAME vix_engine_msvc_argument_file_tests COMMAND vix_engine_msvc_argument_file_tests)
set_tests_properties(vix_engine_msvc_argument_file_tests PROPERTIES TIMEOUT 60)

# Real runtime-free COFF/PE integration on a non-Windows host. The dependency
# report adapter is test-only; actual Windows/MSVC qualification is separate.
if(CMAKE_HOST_SYSTEM_NAME STREQUAL "Linux")
  find_program(VIX_ENGINE_TEST_CLANG_CL_DRIVER NAMES clang-17 clang)
  find_program(VIX_ENGINE_TEST_LLD_LINK NAMES lld-link)
  find_program(VIX_ENGINE_TEST_LLVM_LIB NAMES llvm-lib)
  if(VIX_ENGINE_TEST_CLANG_CL_DRIVER AND VIX_ENGINE_TEST_LLD_LINK AND VIX_ENGINE_TEST_LLVM_LIB)
    add_executable(vix_engine_native_msvc_planning_tests NativeMsvcPlanningTests.cpp)
    target_link_libraries(vix_engine_native_msvc_planning_tests PRIVATE vix::engine)
    target_compile_definitions(vix_engine_native_msvc_planning_tests PRIVATE
      VIX_ENGINE_TEST_CLANG="${VIX_ENGINE_TEST_CLANG_CL_DRIVER}"
      VIX_ENGINE_TEST_LLD_LINK="${VIX_ENGINE_TEST_LLD_LINK}"
      VIX_ENGINE_TEST_LLVM_LIB="${VIX_ENGINE_TEST_LLVM_LIB}")
    target_compile_definitions(vix_engine_msvc_argument_file_tests PRIVATE
      VIX_ENGINE_TEST_CLANG="${VIX_ENGINE_TEST_CLANG_CL_DRIVER}"
      VIX_ENGINE_TEST_LLD_LINK="${VIX_ENGINE_TEST_LLD_LINK}"
      VIX_ENGINE_TEST_LLVM_LIB="${VIX_ENGINE_TEST_LLVM_LIB}")
    add_test(NAME vix_engine_native_msvc_planning_tests COMMAND vix_engine_native_msvc_planning_tests)
    set_tests_properties(vix_engine_native_msvc_planning_tests PROPERTIES TIMEOUT 90)
  endif()
endif()

add_executable(vix_engine_native_pe_runtime_tests NativePeRuntimeTests.cpp)
target_link_libraries(vix_engine_native_pe_runtime_tests PRIVATE vix::engine)
add_test(NAME vix_engine_native_pe_runtime_tests COMMAND vix_engine_native_pe_runtime_tests)
set_tests_properties(vix_engine_native_pe_runtime_tests PROPERTIES TIMEOUT 30)

add_executable(vix_engine_native_runtime_tests NativeRuntimeTests.cpp)
target_link_libraries(vix_engine_native_runtime_tests PRIVATE vix::engine)
add_test(NAME vix_engine_native_runtime_tests COMMAND vix_engine_native_runtime_tests)
set_tests_properties(vix_engine_native_runtime_tests PROPERTIES TIMEOUT 30)

add_executable(vix_engine_native_sdk_target_tests NativeSdkTargetTests.cpp)
target_link_libraries(vix_engine_native_sdk_target_tests PRIVATE vix::engine)
add_test(NAME vix_engine_native_sdk_target_tests COMMAND vix_engine_native_sdk_target_tests)
set_tests_properties(vix_engine_native_sdk_target_tests PROPERTIES TIMEOUT 30)

if (CMAKE_SYSTEM_NAME STREQUAL "Linux")
  add_executable(vix_engine_native_sdk_runtime_tests NativeSdkRuntimeTests.cpp)
  target_link_libraries(vix_engine_native_sdk_runtime_tests PRIVATE vix::engine)
  target_compile_definitions(vix_engine_native_sdk_runtime_tests PRIVATE VIX_ENGINE_TEST_COMPILER="${CMAKE_CXX_COMPILER}")
  add_test(NAME vix_engine_native_sdk_runtime_tests COMMAND vix_engine_native_sdk_runtime_tests)
  set_tests_properties(vix_engine_native_sdk_runtime_tests PROPERTIES TIMEOUT 90)
endif()

if (CMAKE_SYSTEM_NAME STREQUAL "Linux")
  add_executable(vix_engine_native_sdk_archive_admission_tests NativeSdkArchiveAdmissionTests.cpp)
  target_link_libraries(vix_engine_native_sdk_archive_admission_tests PRIVATE vix::engine)
  target_compile_definitions(vix_engine_native_sdk_archive_admission_tests PRIVATE
    VIX_ENGINE_TEST_COMPILER="${CMAKE_CXX_COMPILER}" VIX_ENGINE_TEST_ARCHIVER="${CMAKE_AR}")
  add_test(NAME vix_engine_native_sdk_archive_admission_tests COMMAND vix_engine_native_sdk_archive_admission_tests)
  set_tests_properties(vix_engine_native_sdk_archive_admission_tests PROPERTIES TIMEOUT 60)
endif()

add_executable(vix_engine_bootstrap_recipe_resolution_tests BootstrapRecipeResolutionTests.cpp)
target_link_libraries(vix_engine_bootstrap_recipe_resolution_tests PRIVATE vix::engine Threads::Threads)
add_test(NAME vix_engine_bootstrap_recipe_resolution_tests COMMAND vix_engine_bootstrap_recipe_resolution_tests)
set_tests_properties(vix_engine_bootstrap_recipe_resolution_tests PROPERTIES TIMEOUT 30)

if (CMAKE_SYSTEM_NAME STREQUAL "Linux" AND CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang" AND NOT CMAKE_CROSSCOMPILING)
  add_executable(vix_engine_native_bootstrap_recipe_tests NativeBootstrapRecipeTests.cpp)
  target_compile_definitions(vix_engine_native_bootstrap_recipe_tests PRIVATE
    VIX_ENGINE_TEST_COMPILER="${CMAKE_CXX_COMPILER}"
    VIX_ENGINE_TEST_C_COMPILER="${VIX_ENGINE_TEST_C_COMPILER}")
  target_link_libraries(vix_engine_native_bootstrap_recipe_tests PRIVATE vix::engine)
  add_test(NAME vix_engine_native_bootstrap_recipe_tests COMMAND vix_engine_native_bootstrap_recipe_tests)
  set_tests_properties(vix_engine_native_bootstrap_recipe_tests PROPERTIES TIMEOUT 90 RUN_SERIAL TRUE)
endif()
