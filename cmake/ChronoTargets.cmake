# Chrono のターゲット（find_package(Chrono) が作る CHRONO_TARGETS）の扱い。
# 本体（CMakeLists.txt）と XR ビューア（xrviewer/CMakeLists.txt）が共用する。

# Chrono 10 以降の find_package(Chrono) の結果を確かめ、つなぐ側へ伝えたくない警告の
# 設定を外す。find_package の直後（同じディレクトリ）で呼ぶ。
function(wiz_check_chrono_targets)
    if(NOT CHRONO_TARGETS)
        message(FATAL_ERROR
            "Chrono 10 or later is required (found ${Chrono_DIR}, which exports no CMake "
            "targets - an older Chrono?). Rebuild Chrono from third_parties/chrono and "
            "install it into an empty folder. See README.md.")
    endif()
    message(STATUS "WizEngine: Chrono ${CHRONO_VERSION} -> ${CHRONO_TARGETS}")
    # 同梱の Chrono のソースに third_parties/patches の直しが当たっているか（#117）。
    # 見るのはソースだけ（入れてあるライブラリの中身は分からない）なので警告に留める。
    set(_nsc "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/../third_parties/chrono/src/chrono/physics/ChContactContainerNSC.cpp")
    if(EXISTS "${_nsc}")
        file(READ "${_nsc}" _nsc_src)
        string(FIND "${_nsc_src}" "++last_contact_rolling;" _nsc_fixed)
        if(_nsc_fixed EQUAL -1)
            message(WARNING
                "third_parties/chrono lacks the NSC rolling-contact fix (#117): rolling-friction "
                "contacts drop out every other step. Apply "
                "third_parties/patches/chrono-10.0.0-nsc-rolling-contacts.patch and rebuild Chrono. "
                "See README.md.")
        endif()
    endif()
    # Chrono は自分の警告レベル（/W4）まで PUBLIC で渡してくる。こちらのコードの警告は
    # こちらで決めるので外す（/wd… は Chrono のヘッダの警告を黙らせる物なので残す）。
    foreach(_t IN LISTS CHRONO_TARGETS)
        get_target_property(_opts ${_t} INTERFACE_COMPILE_OPTIONS)
        if(_opts)
            list(FILTER _opts EXCLUDE REGEX "/W[0-4]")
            set_target_properties(${_t} PROPERTIES INTERFACE_COMPILE_OPTIONS "${_opts}")
        endif()
    endforeach()
endfunction()

# Chrono が共有ライブラリ（Windows の DLL）なら exe の隣へ写す。
function(wiz_copy_chrono_dlls target)
    if(NOT WIN32)
        return()
    endif()
    set(_dlls "")
    foreach(_t IN LISTS CHRONO_TARGETS)
        get_target_property(_type ${_t} TYPE)
        if(_type STREQUAL "SHARED_LIBRARY")
            list(APPEND _dlls "$<TARGET_FILE:${_t}>")
        endif()
    endforeach()
    if(_dlls)
        add_custom_command(TARGET ${target} POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E copy_if_different ${_dlls} $<TARGET_FILE_DIR:${target}>
            COMMENT "Copying the Chrono DLLs next to ${target}")
    endif()
endfunction()
