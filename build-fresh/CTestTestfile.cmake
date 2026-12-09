# CMake generated Testfile for 
# Source directory: /Users/delin/git/Pair-wise-GSB/workbench/data/season-20261109/artifacts/reczz28eVLk5wSLz/workspace
# Build directory: /Users/delin/git/Pair-wise-GSB/workbench/data/season-20261109/artifacts/reczz28eVLk5wSLz/workspace/build-fresh
# 
# This file includes the relevant testing commands required for 
# testing this directory and lists subdirectories to be tested as well.
add_test(mcap_unit "/Users/delin/git/Pair-wise-GSB/workbench/data/season-20261109/artifacts/reczz28eVLk5wSLz/workspace/build-fresh/mcap_tests")
set_tests_properties(mcap_unit PROPERTIES  ENVIRONMENT "ASAN_OPTIONS=detect_leaks=0" _BACKTRACE_TRIPLES "/Users/delin/git/Pair-wise-GSB/workbench/data/season-20261109/artifacts/reczz28eVLk5wSLz/workspace/CMakeLists.txt;48;add_test;/Users/delin/git/Pair-wise-GSB/workbench/data/season-20261109/artifacts/reczz28eVLk5wSLz/workspace/CMakeLists.txt;0;")
add_test(mcap_fuzz_check "/Users/delin/git/Pair-wise-GSB/workbench/data/season-20261109/artifacts/reczz28eVLk5wSLz/workspace/build-fresh/mcap_fuzz_check" "2000" "123456789")
set_tests_properties(mcap_fuzz_check PROPERTIES  ENVIRONMENT "ASAN_OPTIONS=detect_leaks=0" _BACKTRACE_TRIPLES "/Users/delin/git/Pair-wise-GSB/workbench/data/season-20261109/artifacts/reczz28eVLk5wSLz/workspace/CMakeLists.txt;55;add_test;/Users/delin/git/Pair-wise-GSB/workbench/data/season-20261109/artifacts/reczz28eVLk5wSLz/workspace/CMakeLists.txt;0;")
