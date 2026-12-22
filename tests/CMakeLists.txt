add_executable(alinux_tests test_alinux.cpp)
target_link_libraries(alinux_tests PRIVATE alinux_core)
target_include_directories(alinux_tests PRIVATE ${ALINUX_INCLUDE_DIR} ${ALINUX_SRC_DIR})
target_compile_options(alinux_tests PRIVATE -Wall -Wextra)

add_test(NAME alinux_tests COMMAND alinux_tests)

# Optional: exercise the parser against a real APK when one is provided.
#   ctest --test-dir build -E real_apk
#   ALINUX_TEST_APK=/path/app.apk ctest --test-dir build -R real_apk
add_test(NAME alinux_tests_real_apk COMMAND alinux_tests "${ALINUX_TEST_APK}")
set_tests_properties(alinux_tests_real_apk PROPERTIES DISABLED TRUE)
