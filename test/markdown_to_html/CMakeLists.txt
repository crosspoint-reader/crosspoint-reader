add_executable(MarkdownToHtmlTest
  MarkdownToHtmlTest.cpp
  ${REPO_ROOT}/lib/Markdown/MarkdownToHtml.cpp
  ${REPO_ROOT}/lib/md4c/src/md4c.c
  ${REPO_ROOT}/lib/Epub/Epub/htmlEntities.cpp
  ${REPO_ROOT}/lib/expat/xmlparse.c
  ${REPO_ROOT}/lib/expat/xmlrole.c
  ${REPO_ROOT}/lib/expat/xmltok.c
)

target_include_directories(MarkdownToHtmlTest PRIVATE
  ${REPO_ROOT}/lib/Markdown
  ${REPO_ROOT}/lib/Epub
  ${REPO_ROOT}/lib/md4c/src
  ${REPO_ROOT}/lib/expat
  ${REPO_ROOT}/test/chapter_html_slim_parser/stubs
)

target_compile_definitions(MarkdownToHtmlTest PRIVATE
  XML_CONTEXT_BYTES=0
  XML_GE=0
)

target_link_libraries(MarkdownToHtmlTest PRIVATE
  crosspoint_test_common
  GTest::gtest_main
)

gtest_discover_tests(MarkdownToHtmlTest)
