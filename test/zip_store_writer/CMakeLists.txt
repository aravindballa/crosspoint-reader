add_executable(ZipStoreWriterTest
  ZipStoreWriterTest.cpp
  ${REPO_ROOT}/lib/ZipFile/ZipStoreWriter.cpp
)

target_include_directories(ZipStoreWriterTest PRIVATE
  ${REPO_ROOT}/lib/ZipFile
)

target_link_libraries(ZipStoreWriterTest PRIVATE
  crosspoint_test_common
  GTest::gtest_main
)

gtest_discover_tests(ZipStoreWriterTest)
