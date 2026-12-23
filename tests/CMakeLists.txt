cmake_minimum_required(VERSION 3.22)

function(turismo_add_test name src)
    add_executable(${name} ${src})
    target_link_libraries(${name} PRIVATE turismovr_core)
    target_compile_options(${name} PRIVATE -Wall -Wextra -Wpedantic)
    add_test(NAME ${name} COMMAND ${name})
endfunction()

turismo_add_test(test_disc_assets test_disc_assets.cpp)
turismo_add_test(test_physics test_physics.cpp)
turismo_add_test(test_cockpit_vr_audio test_cockpit_vr_audio.cpp)
turismo_add_test(test_game_session test_game_session.cpp)
