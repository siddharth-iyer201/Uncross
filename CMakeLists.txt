cmake_minimum_required(VERSION 3.20)
project(Uncross LANGUAGES CXX)

set(CMAKE_CXX_EXTENSIONS OFF)

add_library(uncross_engine engine/order_book.cpp engine/auction.cpp engine/journal.cpp)
target_include_directories(uncross_engine PUBLIC engine)
target_compile_features(uncross_engine PUBLIC cxx_std_20)

add_library(uncross_journal journal/journaled_order_book.cpp)
target_include_directories(uncross_journal PUBLIC journal)
target_link_libraries(uncross_journal PUBLIC uncross_engine)

add_executable(uncross_matcher server/matcher.cpp)
target_link_libraries(uncross_matcher PRIVATE uncross_journal)

add_executable(uncross_bench EXCLUDE_FROM_ALL bench/benchmark.cpp)
target_link_libraries(uncross_bench PRIVATE uncross_engine)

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

    add_executable(auction_tests tests/auction_tests.cpp)
    target_link_libraries(auction_tests PRIVATE uncross_engine)
    foreach(case IN ITEMS volume imbalance reference priority no-cross prevention risk extremes)
        add_test(NAME auction.${case} COMMAND auction_tests ${case})
    endforeach()

    add_executable(journal_tests tests/journal_tests.cpp)
    target_link_libraries(journal_tests PRIVATE uncross_journal)
    foreach(case IN ITEMS mixed empty auction invalid restart_write restart_reopen)
        add_test(NAME journal.${case} COMMAND journal_tests ${case})
    endforeach()

    # CTest launches separate processes, sharing only the journal on disk.
    set_tests_properties(journal.restart_write PROPERTIES FIXTURES_SETUP journal_restart)
    set_tests_properties(journal.restart_reopen PROPERTIES FIXTURES_REQUIRED journal_restart)

    find_package(Python3 3.10 REQUIRED COMPONENTS Interpreter)
    add_executable(fuzz_driver refmodel/driver.cpp)
    target_link_libraries(fuzz_driver PRIVATE uncross_engine)
    add_test(NAME refmodel.unit COMMAND ${Python3_EXECUTABLE} -B -m unittest refmodel.test_model)
    add_test(NAME refmodel.fuzz COMMAND ${Python3_EXECUTABLE} -B -m refmodel.fuzz
             --engine $<TARGET_FILE:fuzz_driver>)
    add_test(NAME auction.fuzz COMMAND ${Python3_EXECUTABLE} -B -m refmodel.auction_fuzz
             --engine $<TARGET_FILE:fuzz_driver>)
    set_tests_properties(refmodel.unit refmodel.fuzz auction.fuzz PROPERTIES
                         WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}")

    foreach(case IN ITEMS roundtrip sequence bots)
        add_test(NAME server.${case}
                 COMMAND ${CMAKE_COMMAND} -E env "UNCROSS_MATCHER=$<TARGET_FILE:uncross_matcher>"
                         ${Python3_EXECUTABLE} -B -m unittest server.test_server.Exchange.test_${case})
        set_tests_properties(server.${case} PROPERTIES
            WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}" TIMEOUT 45)
    endforeach()
endif()
