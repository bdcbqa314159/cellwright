cmake_minimum_required(VERSION 3.20)

project(cellwright
    VERSION   0.1.0
    LANGUAGES CXX
    DESCRIPTION "Cross-platform quantitative spreadsheet"
)

# ── Global settings ──────────────────────────────────────────────

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# MSVC reports __cplusplus as 199711L unless told otherwise, which silently defeats
# every `#if __cplusplus >= 201703L` feature guard in our dependencies. DuckDB's
# Exception::UncaughtException() is one: with a wrong __cplusplus it takes the pre-C++17
# branch and calls std::uncaught_exception(), which MSVC removed in C++20 mode — and it
# is in C++20 mode because the standard set above is inherited by every subproject.
# Set globally and BEFORE Dependencies.cmake so dependencies see it too.
add_compile_options($<$<CXX_COMPILER_ID:MSVC>:/Zc:__cplusplus>)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

set(CMAKE_RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/bin)
set(CMAKE_LIBRARY_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/bin)
set(CMAKE_ARCHIVE_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/lib)

# ── Options ──────────────────────────────────────────────────────

option(CELLWRIGHT_BUILD_PLUGINS "Build bundled plugins"  ON)
option(CELLWRIGHT_BUILD_TESTS   "Build test suite"       ON)
# OFF builds cellwright_core and the tests only, skipping the GUI executable and its
# dependencies. That is what makes a GCC build possible on macOS: GLFW and the native
# file-dialog library carry Objective-C sources that GCC cannot compile, while
# cellwright_core and the whole test suite are GUI-free. See the `gcc` CMake preset.
option(CELLWRIGHT_BUILD_APP     "Build the GUI application" ON)

# ── Dependencies ─────────────────────────────────────────────────

include(cmake/Dependencies.cmake)

# ── Core static library ─────────────────────────────────────────
# Everything except main.cpp and UI code. Tests link against this
# to avoid recompiling sources.

# ── Warnings ─────────────────────────────────────────────────────
# Applied per-target, never globally: a global add_compile_options would also
# cover every FetchContent dependency, which emits ~149 warnings we do not own
# and cannot fix. -Werror is deliberately NOT set yet — only macOS is in the CI
# matrix, and GCC/MSVC emit different warnings we currently cannot see, so it
# would break the unverified platforms on diagnostics nobody can read
# (OPEN.md #10).
function(cellwright_set_warnings target)
    if(MSVC)
        target_compile_options(${target} PRIVATE /W4)
    else()
        target_compile_options(${target} PRIVATE -Wall -Wextra)
        # -Wno-attributes, GCC only (Clang never emits it) — see OPEN.md #17.
        # PyFunctionPlugin holds pybind11 types, which pybind11 marks hidden, so GCC
        # flags the default-visibility/hidden-member mismatch. Marking the class hidden
        # is viral: it cascades PyFunctionPlugin -> PluginManager -> SessionState -> App
        # -> every ui/ signature. Suppressing one GCC diagnostic beats spreading a
        # visibility attribute through the whole application.
        if(CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
            target_compile_options(${target} PRIVATE -Wno-attributes)
        endif()
    endif()
endfunction()

add_library(cellwright_core STATIC
    # core
    src/core/ArrowBridge.cpp
    src/core/Arena.cpp
    src/core/CellAddress.cpp
    src/core/CellFormat.cpp
    src/core/CellValue.cpp
    src/core/Column.cpp
    src/core/Command.cpp
    src/core/DateSerial.cpp
    src/core/DuckDBEngine.cpp
    src/core/Sheet.cpp
    src/core/SimdOps.cpp
    src/core/Workbook.cpp
    # session (session-scoped state, L3)
    src/session/Settings.cpp
    src/session/SessionState.cpp
    src/session/AutoSave.cpp
    # services (orchestrate core + formula)
    src/services/CellInputService.cpp
    src/services/FormulaAdjust.cpp
    src/services/Clipboard.cpp
    # formula
    src/formula/AsyncRecalcEngine.cpp
    src/formula/DependencyGraph.cpp
    src/formula/Evaluator.cpp
    src/formula/FunctionRegistry.cpp
    src/formula/Parser.cpp
    src/formula/Tokenizer.cpp
    # builtins
    src/builtin/LogicFunctions.cpp
    src/builtin/MathFunctions.cpp
    src/builtin/SqlFunction.cpp
    src/builtin/StatFunctions.cpp
    src/builtin/TextFunctions.cpp
    # io
    src/io/CsvIO.cpp
    src/io/WorkbookIO.cpp
    # plugin
    src/plugin/PluginAllowlist.cpp
    src/plugin/PluginManager.cpp
    src/plugin/PyFunctionPlugin.cpp
)

target_include_directories(cellwright_core PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/src
)

if(CMAKE_SYSTEM_PROCESSOR MATCHES "x86_64|AMD64")
    if(MSVC)
        target_compile_options(cellwright_core PRIVATE /arch:AVX2)
    else()
        target_compile_options(cellwright_core PRIVATE -mavx2 -mfma)
    endif()
endif()

cellwright_set_warnings(cellwright_core)

target_link_libraries(cellwright_core PUBLIC
    plugin_arch
    pybind11::embed
    duckdb
)

if(CELLWRIGHT_BUILD_APP)

    # ── UI library ───────────────────────────────────────────────────
    # ui/ lives in a library, not just the executable, so the test target can link it
    # (specs/03_headless_ui_tests.md). imgui_core and ImPlot are both portable, so the
    # only thing still keeping this inside the CELLWRIGHT_BUILD_APP guard is nfd:
    # MainWindowActions and ChartPanel call it directly. The next slice injects that
    # as a port, after which this target moves out of the guard and becomes reachable
    # from the gcc preset.
    add_library(cellwright_ui STATIC
        src/ui/AutocompletePopup.cpp
        src/ui/CellEditor.cpp
        src/ui/ChartPanel.cpp
        src/ui/FindBar.cpp
        src/ui/FormulaBar.cpp
        src/ui/MainWindow.cpp
        src/ui/MainWindowActions.cpp
        src/ui/MainWindowChrome.cpp
        src/ui/MainWindowInput.cpp
        src/ui/MainWindowMenu.cpp
        src/ui/MainWindowModals.cpp
        src/ui/SpreadsheetGrid.cpp
        src/ui/SqlPanel.cpp
        src/ui/StyleSetup.cpp
    # stb's implementation lives here because ChartPanel::export_png is its only
    # consumer; leaving it in the executable left cellwright_ui undefined.
    src/util/stb_image_write_impl.cpp
        src/ui/ToastManager.cpp
    )

    target_link_libraries(cellwright_ui PUBLIC cellwright_core imgui_core implot_lib nfd)

    # ChartPanel::export_png calls glReadPixels directly, so the library genuinely needs
    # the platform GL today. Declared here rather than left for each consumer to patch.
    # The FramebufferReader port removes this, together with nfd above.
    if(APPLE)
        target_link_libraries(cellwright_ui PUBLIC "-framework OpenGL")
    elseif(WIN32)
        target_link_libraries(cellwright_ui PUBLIC opengl32)
    elseif(UNIX)
        target_link_libraries(cellwright_ui PUBLIC GL)
    endif()
    cellwright_set_warnings(cellwright_ui)

    if(APPLE)
        # OpenGL is deprecated on macOS. Acknowledged, not fixed — see OPEN.md #9.
        target_compile_definitions(cellwright_ui PRIVATE GL_SILENCE_DEPRECATION)
    endif()


    # ── Main executable ──────────────────────────────────────────────

    add_executable(cellwright
        src/main.cpp
        # app
        src/app/App.cpp
        # ui
        # plugin (UI-facing)
        src/plugin/DropHandler.cpp
        # util
        )

    target_compile_definitions(cellwright PRIVATE
        IMGUI_FONT_DIR="${imgui_SOURCE_DIR}/misc/fonts"
    )

    cellwright_set_warnings(cellwright)

    if(APPLE)
        # OpenGL is deprecated on macOS. Acknowledged, not fixed — see OPEN.md #9.
        target_compile_definitions(cellwright PRIVATE GL_SILENCE_DEPRECATION)
    endif()

    target_link_libraries(cellwright PRIVATE
        cellwright_ui   # carries cellwright_core, imgui_core and implot_lib
        imgui_backends  # platform + renderer glue; carries glfw
        nfd
    )

    if(APPLE)
        target_link_libraries(cellwright PRIVATE
            "-framework OpenGL"
            "-framework Cocoa"
            "-framework IOKit"
            "-framework CoreVideo"
        )
    elseif(UNIX AND NOT WIN32)
        target_link_libraries(cellwright PRIVATE GL dl)
    elseif(WIN32)
        target_link_libraries(cellwright PRIVATE opengl32)
    endif()

endif()

# ── Plugins ──────────────────────────────────────────────────────

if(CELLWRIGHT_BUILD_PLUGINS)
    add_subdirectory(plugins)
endif()

# ── Tests ────────────────────────────────────────────────────────

if(CELLWRIGHT_BUILD_TESTS)
    enable_testing()
    add_subdirectory(tests)
endif()
