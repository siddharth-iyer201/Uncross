cmake_minimum_required(VERSION 3.20)
project(Uncross LANGUAGES CXX)

set(CMAKE_CXX_EXTENSIONS OFF)

add_library(uncross_engine engine/order_book.cpp)
target_include_directories(uncross_engine PUBLIC engine)
target_compile_features(uncross_engine PUBLIC cxx_std_20)

include(CTest)
if(BUILD_TESTING)
    add_executable(order_book_tests tests/order_book_tests.cpp)
    target_link_libraries(order_book_tests PRIVATE uncross_engine)

    foreach(case IN ITEMS
            add cancel duplicate-id unknown-id
            full-fill partial-fill price-improvement fifo
            empty-market market-walk duplicate-submit
            ioc-partial fok-fill fok-atomic
            price-collar collar-extremes max-quantity self-trade)
        add_test(NAME order_book.${case} COMMAND order_book_tests ${case})
    endforeach()
endif()
