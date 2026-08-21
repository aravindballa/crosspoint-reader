add_executable(ReadwiseListParserTest
  ReadwiseListParserTest.cpp
  ${REPO_ROOT}/lib/JsonParser/ReadwiseListParser.cpp
  ${REPO_ROOT}/lib/JsonParser/StreamingJsonParser.cpp
)

target_include_directories(ReadwiseListParserTest PRIVATE
  ${REPO_ROOT}/lib/JsonParser
)

target_link_libraries(ReadwiseListParserTest PRIVATE
  crosspoint_test_common
  GTest::gtest_main
)

gtest_discover_tests(ReadwiseListParserTest)
