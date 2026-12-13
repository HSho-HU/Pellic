# ctest guard: a header edit must rebuild every object that includes it. Stale objects built against an
# older class layout crashed the first screenshot once (see CMakeLists.txt, "Every object depends on
# every header"). Run as: cmake -DNINJA=<ninja> -DBUILD_DIR=<dir> -P check_build_deps.cmake
foreach(obj
        "CMakeFiles/Pellic.dir/src/app.cpp.obj"
        "CMakeFiles/Pellic.dir/src/main.cpp.obj"
        "CMakeFiles/pellic_core.dir/src/ui/capture_overlay.cpp.obj"
        "CMakeFiles/pellic_core.dir/src/ui/gallery_window.cpp.obj")
    execute_process(
        COMMAND "${NINJA}" -C "${BUILD_DIR}" -t query "${obj}"
        OUTPUT_VARIABLE out ERROR_VARIABLE err RESULT_VARIABLE rc)
    if(NOT rc EQUAL 0)
        message(FATAL_ERROR "ninja -t query ${obj} failed: ${err}")
    endif()
    foreach(header "src/ui/capture_overlay.h" "src/app.h" "src/ui/gallery_window.h")
        string(FIND "${out}" "${header}" pos)
        if(pos EQUAL -1)
            message(FATAL_ERROR "${obj} does not depend on ${header}: a header edit would leave it stale")
        endif()
    endforeach()
endforeach()
message(STATUS "every object depends on the layout-defining headers")
