add_executable(extsort_demo demo.cpp)
target_link_libraries(extsort_demo PRIVATE extsort)
target_compile_options(extsort_demo PRIVATE
    -Wall -Wextra -Wconversion -Werror -pedantic
)
