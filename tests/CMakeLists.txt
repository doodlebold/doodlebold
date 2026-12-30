find_package(GTest REQUIRED)
include(GoogleTest)

# Labels pick what a test preset runs (CMakePresets.json): unit, threads, ui, ui-opengl, tool-scripts, brush-pixels-subset,
# brush-pixels-all, brush-pixels-cores and speed-budget. tools/README.md says which preset runs which.
# The benches and hand-run probes are timing tools, not tests: built only when asked for, as tools/compare_brush_speed.py does.
option(DOODLEBOLD_BUILD_BENCHES "Build the benches and hand-run probes, and their speed-budget tests" OFF)

# Test code compiles at -O1 without debug info, about half the time; the code under test keeps its own flags.
add_compile_options("$<$<AND:$<CONFIG:RelWithDebInfo>,$<CXX_COMPILER_ID:GNU,Clang>>:-O1;-g0>")

add_executable(doodlebold_unit_tests
  unit/test_stroke_painter.cpp
  unit/test_brush_settings.cpp
  unit/test_clone_stamp.cpp
  unit/test_pixel_line.cpp
  unit/test_quick_shape.cpp
  unit/test_maths.cpp
  unit/test_stroke_smoother.cpp
  unit/test_rebuilt_stroke.cpp
  unit/test_event_backlog.cpp
  unit/test_dab_tip.cpp
  unit/test_stamp_tip.cpp
  unit/test_shrunk_pictures.cpp
  unit/test_mixing_pictures.cpp
  unit/test_water_color_checks.cpp
  unit/test_stroke_replay.cpp
  unit/test_color_panel_core.cpp
  unit/test_characters.cpp
  unit/test_text_content.cpp
  unit/test_document_undo.cpp
  unit/test_undo_disk.cpp
  unit/test_tablet_stats.cpp
  unit/test_tiled_image.cpp
  unit/test_off_canvas.cpp
  unit/test_toolbox.cpp
  unit/test_brush_resources.cpp
  unit/test_brush_pack.cpp
  unit/test_inflate.cpp
  unit/test_layer_stack.cpp
  unit/test_compositor.cpp
  unit/test_blend_ops.cpp
  unit/test_layer_paper.cpp
  unit/test_format_plugins.cpp
  unit/test_plugin_host.cpp
  unit/test_plugin_loader.cpp
  unit/test_plugin_filters.cpp
  unit/test_plugin_text_layers.cpp
  unit/test_ffmpeg.cpp
  unit/test_app_identity.cpp
  unit/test_layer_ops.cpp
  unit/test_layer_styles.cpp
  unit/test_style_render.cpp
  unit/test_style_pixels.cpp
  unit/test_styles_on_canvas.cpp
  unit/test_styles_in_files.cpp
  unit/test_mipmap_chain.cpp
  unit/test_view_navigator.cpp
  unit/test_view_text.cpp
  unit/test_cpu_cores.cpp
  unit/test_strokes_painting.cpp
  unit/test_canvas_idle.cpp
  unit/test_selection.cpp
  unit/test_area_fill.cpp
  unit/test_magic_wand.cpp
  unit/test_document_selection.cpp
  unit/test_selection_painting.cpp
  unit/test_selection_undo.cpp
  unit/test_transform.cpp
  unit/test_warp.cpp
  unit/test_document_transform.cpp
  unit/test_fixed_tools.cpp
  unit/test_selection_outline.cpp
  unit/test_transform_session.cpp
  unit/test_transform_gpu_preview.cpp
  unit/test_doodle_format.cpp
  unit/test_older_files.cpp
  unit/test_random_saves.cpp
  unit/test_split_tile_codec.cpp
  unit/test_modelled_tile_codec.cpp
  unit/test_safe_save.cpp
  unit/test_file_swap.cpp
  unit/test_file_path.cpp
  unit/ShortName.h
  unit/test_file_limits.cpp
  unit/test_animation.cpp
  unit/test_frame_commands.cpp
  unit/test_frame_layers.cpp
  unit/test_frame_store.cpp
  unit/test_animation_video.cpp
  unit/test_sound_mix.cpp
  unit/test_animation_gif.cpp
  unit/test_image_formats.cpp
  unit/test_layer_commands.cpp
  unit/test_canvas_size.cpp
  unit/test_layer_masks.cpp
  unit/test_psd_format.cpp
  unit/test_canvas_background.cpp
  unit/test_new_canvas.cpp
  unit/test_canvas_memory.cpp
  unit/test_jpeg_codec.cpp
  unit/test_jpeg_preview.cpp
  unit/test_timelapse.cpp
  unit/test_project_links.cpp
  unit/test_build_info.cpp
  unit/test_update_check.cpp
  unit/test_effects.cpp
  unit/test_recovery_store.cpp
  unit/test_composites.cpp
  unit/test_cell_thumbnail.cpp
  unit/test_composite_playback.cpp
  unit/test_composite_files.cpp
  unit/ThreadCheck.h
  unit/IoTestSupport.h
  unit/FfmpegTestSupport.h
  unit/GifTestSupport.h
)
target_link_libraries(doodlebold_unit_tests PRIVATE doodlebold_core doodlebold_miniz GTest::gtest_main)
# Qt's messages to stderr, not journald: StderrLogging.cpp says why.
target_sources(doodlebold_unit_tests PRIVATE unit/StderrLogging.cpp)
# The tests' settings in a folder of their own, not the installed program's: OwnSettings.cpp says why.
target_sources(doodlebold_unit_tests PRIVATE unit/OwnSettings.cpp)
# A picture reader outside the allow-list, to show which reads never offer it a file: ImageReaderSpy.h says why.
target_sources(doodlebold_unit_tests PRIVATE unit/ImageReaderSpy.cpp unit/ImageReaderSpy.h)
# The thread sanitizer can't see Qt's thread joins without it: TsanClockJoin.cpp says why.
if(DOODLEBOLD_SANITIZE MATCHES "thread" AND CMAKE_SYSTEM_NAME STREQUAL "Linux")
  target_sources(doodlebold_unit_tests PRIVATE TsanClockJoin.cpp)
endif()
target_compile_definitions(doodlebold_unit_tests PRIVATE DOODLEBOLD_FIXTURE_DIR="${CMAKE_CURRENT_SOURCE_DIR}/fixtures")
set_source_files_properties(unit/test_style_pixels.cpp PROPERTIES
  COMPILE_DEFINITIONS DOODLEBOLD_STYLE_PIXELS_OUT="${CMAKE_CURRENT_BINARY_DIR}/style-pixels-differences")
doodlebold_set_warnings(doodlebold_unit_tests)
# Format plugins for test_plugin_loader, each in a folder of its own.
set(test_plugins "${CMAKE_CURRENT_BINARY_DIR}/test-plugins")
doodlebold_add_format_plugin(test_plugin_layer_dump OUTPUT_DIRECTORY "${test_plugins}/layer_dump" SOURCES plugins/layer_dump.c)
foreach(variant NO_ENTRY FUTURE_VERSION DECLINES BROKEN_FORMATS CLAIMS)
  string(TOLOWER ${variant} folder)
  doodlebold_add_format_plugin(test_plugin_${folder} OUTPUT_DIRECTORY "${test_plugins}/${folder}" SOURCES plugins/bad_plugins.c)
  target_compile_definitions(test_plugin_${folder} PRIVATE ${variant})
  list(APPEND test_plugin_targets test_plugin_${folder})
endforeach()
# Plugins that describe themselves, or were built before they could, for the loader's summaries.
foreach(variant DESCRIBED PLAIN_SOURCE OLD_SIZE DESCRIBED_ONLY)
  string(TOLOWER ${variant} folder)
  doodlebold_add_format_plugin(test_plugin_${folder} OUTPUT_DIRECTORY "${test_plugins}/${folder}" SOURCES plugins/described_plugin.c)
  target_compile_definitions(test_plugin_${folder} PRIVATE ${variant})
  list(APPEND test_plugin_targets test_plugin_${folder})
endforeach()
# Plugins that crash, hang, babble or pry, for io::PluginHost's tests.
foreach(variant CRASH HANG HANG_ON_LOAD BABBLE PRY)
  string(TOLOWER ${variant} folder)
  doodlebold_add_format_plugin(test_plugin_${folder} OUTPUT_DIRECTORY "${test_plugins}/${folder}" SOURCES plugins/misbehaving_plugin.c)
  target_compile_definitions(test_plugin_${folder} PRIVATE ${variant})
  list(APPEND test_plugin_targets test_plugin_${folder})
endforeach()
# Filter plugins, each in a folder of its own: tests/plugins/filter_plugin.c.
foreach(variant FILTERS HANG BAD_FILTERS SUFFIXES LATER_SIZE)
  string(TOLOWER ${variant} folder)
  doodlebold_add_format_plugin(test_plugin_filter_${folder} OUTPUT_DIRECTORY "${test_plugins}/filter_${folder}" SOURCES plugins/filter_plugin.c)
  target_compile_definitions(test_plugin_filter_${folder} PRIVATE ${variant})
  list(APPEND test_plugin_targets test_plugin_filter_${folder})
endforeach()
# Text layers through the helper: tests/plugins/text_plugin.c.
doodlebold_add_format_plugin(test_plugin_text_layers OUTPUT_DIRECTORY "${test_plugins}/text_layers" SOURCES plugins/text_plugin.c)
target_compile_definitions(test_plugin_text_layers PRIVATE HEIGHT_SIZES)
list(APPEND test_plugin_targets test_plugin_text_layers)
# The same plugin built against a copy of the header as it was before runs said whether their size is the font's height
# (plugins/header-before-size, kept as it was): its runs are shorter, and their sizes stay the em.
doodlebold_add_format_plugin(test_plugin_old_text_layers OUTPUT_DIRECTORY "${test_plugins}/old_text_layers" SOURCES plugins/text_plugin.c)
target_include_directories(test_plugin_old_text_layers BEFORE PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/plugins/header-before-size)
list(APPEND test_plugin_targets test_plugin_old_text_layers)
# The layer dump plugin again, built against a copy of the interface's header as it was before text layers were added to it
# (plugins/header-before-text, kept as it was): a plugin built then still reads and writes every layer field.
doodlebold_add_format_plugin(test_plugin_old_layer_dump OUTPUT_DIRECTORY "${test_plugins}/old_layer_dump" SOURCES plugins/layer_dump.c)
target_include_directories(test_plugin_old_layer_dump BEFORE PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/plugins/header-before-text)
list(APPEND test_plugin_targets test_plugin_old_layer_dump)
# The examples as the program's plugins folder has them, each alone in a folder, so a test of one loads only it.
foreach(example farbfeld sepia warble)
  doodlebold_add_format_plugin(test_plugin_example_${example} OUTPUT_DIRECTORY "${test_plugins}/example_${example}"
                               SOURCES ${CMAKE_SOURCE_DIR}/plugins/examples/${example}/${example}.c)
  set_target_properties(test_plugin_example_${example} PROPERTIES OUTPUT_NAME ${example})
  list(APPEND test_plugin_targets test_plugin_example_${example})
endforeach()
add_dependencies(doodlebold_unit_tests test_plugin_layer_dump ${test_plugin_targets} doodlebold-plugin-host)
target_compile_definitions(doodlebold_unit_tests PRIVATE DOODLEBOLD_TEST_PLUGIN_DIR="${test_plugins}"
                           DOODLEBOLD_EXAMPLE_PLUGIN_DIR="${test_plugins}/example_farbfeld"
                           DOODLEBOLD_PLUGIN_HOST="$<TARGET_FILE:doodlebold-plugin-host>")
# A home of their own, as the UI tests have: the tests never see the real settings or files of this computer.
set(unit_home "${CMAKE_CURRENT_BINARY_DIR}/unit-home")
file(MAKE_DIRECTORY "${unit_home}")
gtest_discover_tests(doodlebold_unit_tests DISCOVERY_MODE PRE_TEST DISCOVERY_TIMEOUT 60 PROPERTIES LABELS unit)
# The home is given by a script run after the discovery, as the threads label below is: gtest_discover_tests splits a PROPERTIES value
# at its semicolons, which kept HOME alone and left the XDG folders, where the settings and files go, at this computer's own.
set(unit_environment_script "${CMAKE_CURRENT_BINARY_DIR}/unit_tests_environment.cmake")
file(WRITE "${unit_environment_script}" "
foreach(test IN LISTS doodlebold_unit_tests_TESTS)
  set_tests_properties(\"\${test}\" PROPERTIES ENVIRONMENT
    \"HOME=${unit_home};XDG_CONFIG_HOME=${unit_home}/config;XDG_DATA_HOME=${unit_home}/data;XDG_CACHE_HOME=${unit_home}/cache\")
endforeach()
")
set_property(DIRECTORY APPEND PROPERTY TEST_INCLUDE_FILES "${unit_environment_script}")
# The thread sanitizer runs the unit suites labelled threads too: every suite but these, which reach no second thread. Run alone,
# each started none, and nothing their test files include, followed all the way down, starts one or takes a lock. A new suite is in
# until it is named here.
set(single_thread_suites BrushPack BrushSettingsClamped BrushSettingsReset BuildInfo Channel Characters ColorAssets ColorAssetsStore
    ColorModels DefaultSettings EventBacklog LayerStack Maths ProjectLinks StabilizerLevel StabilizerLevelLabel TabletStats
    TextContent TiledImage ToolType UpdateCheck ViewNavigator ViewNavigatorHome ViewText)
list(JOIN single_thread_suites "|" single_thread_suites_regex)
# The tests are found when ctest starts (PRE_TEST), so the label is given then too, by a script run after the discovery's own.
set(threads_label_script "${CMAKE_CURRENT_BINARY_DIR}/label_thread_suites.cmake")
file(WRITE "${threads_label_script}" "
foreach(test IN LISTS doodlebold_unit_tests_TESTS)
  if(NOT test MATCHES \"^(${single_thread_suites_regex})\\\\.\")
    set_tests_properties(\"\${test}\" PROPERTIES LABELS \"unit;threads\")
  endif()
endforeach()
")
set_property(DIRECTORY APPEND PROPERTY TEST_INCLUDE_FILES "${threads_label_script}")

# The split tile codec's tests again, with the codec built as test code (-O1, above) rather than as the library (-O2): GCC 16
# miscompiled a prototype of it at -O1 only (lossless-codec research), so it is tested built both ways.
add_executable(doodlebold_split_codec_tests unit/test_split_tile_codec.cpp ${PROJECT_SOURCE_DIR}/src/core/io/SplitTileCodec.cpp)
target_include_directories(doodlebold_split_codec_tests PRIVATE ${PROJECT_SOURCE_DIR}/src)
target_link_libraries(doodlebold_split_codec_tests PRIVATE doodlebold_miniz Qt6::Core Qt6::Gui GTest::gtest_main)
doodlebold_set_warnings(doodlebold_split_codec_tests)
gtest_discover_tests(doodlebold_split_codec_tests DISCOVERY_MODE PRE_TEST TEST_PREFIX "BuiltAsTests." PROPERTIES LABELS unit)
# The Modelled tile codec's tests likewise, with the codec built as test code (-O1) as well as in the unit tests (-O2).
add_executable(doodlebold_modelled_codec_tests unit/test_modelled_tile_codec.cpp ${PROJECT_SOURCE_DIR}/src/core/io/ModelledTileCodec.cpp)
target_include_directories(doodlebold_modelled_codec_tests PRIVATE ${PROJECT_SOURCE_DIR}/src)
target_link_libraries(doodlebold_modelled_codec_tests PRIVATE Qt6::Core Qt6::Gui GTest::gtest_main)
doodlebold_set_warnings(doodlebold_modelled_codec_tests)
gtest_discover_tests(doodlebold_modelled_codec_tests DISCOVERY_MODE PRE_TEST TEST_PREFIX "BuiltAsTests." PROPERTIES LABELS unit)

# UI tests: need QApplication (offscreen platform), so they live in their own executable.
add_executable(doodlebold_ui_tests ui/test_document_tabs.cpp ui/test_color_panel.cpp ui/test_text_layers.cpp ui/test_platform.cpp ui/test_theme.cpp ui/test_value_bar.cpp ui/test_glass_popups.cpp ui/test_dialog_glass.cpp ui/test_brush_resource_rows.cpp ui/test_timelapse_ui.cpp ui/test_timeline_ui.cpp ui/test_composites_ui.cpp ui/test_frames_menu.cpp ui/test_layer_panel.cpp ui/test_layer_styles_ui.cpp
                               ui/test_canvas_background_stroke.cpp ui/test_navigator_panel.cpp ui/test_tool_panel.cpp ui/test_selection_tools.cpp ui/test_selection_menus.cpp ui/test_file_ui.cpp ui/test_menus.cpp ui/test_options.cpp ui/test_memory_notice.cpp ui/test_update_notice.cpp ui/test_quick_bar.cpp ui/test_window_margins.cpp ui/test_panel_divider.cpp ui/test_panel_layout.cpp ui/test_button_tips.cpp ui/test_about.cpp ui/test_crash_report.cpp ui/test_toast.cpp ui/test_held_keys.cpp ui/test_quick_shapes.cpp ui/test_shift_line.cpp ui/test_effects_ui.cpp ui/test_recovery.cpp
                               ui/test_resources_page.cpp ui/test_bucket_and_keys.cpp ui/test_tool_tips.cpp ui/test_canvas_display.cpp ui/test_canvas_on_gl.cpp ui/CanvasFrames.h ui/test_canvas_size_dialogs.cpp ui/test_small_display.cpp ui/test_ui_size.cpp ui/test_screen_fit.cpp ui/test_gif_ui.cpp ui/test_silent_sound.cpp ui/test_dialog_wheel.cpp ui/test_detected_tablet.cpp ui/test_floating_textures.cpp
                               ui/ScreenshotSupport.h ui/CrashStack.h ui/CrashStack.cpp
                               ${CMAKE_SOURCE_DIR}/resources/doodlebold.qrc)  # icons and theme, as in the app
target_link_libraries(doodlebold_ui_tests PRIVATE doodlebold_ui GTest::gtest $<$<PLATFORM_ID:Windows>:dbghelp>)
doodlebold_set_warnings(doodlebold_ui_tests)
target_compile_definitions(doodlebold_ui_tests PRIVATE DOODLEBOLD_FIXTURE_DIR="${CMAKE_CURRENT_SOURCE_DIR}/fixtures")
# The text-layer plugins and the helper, for the tests of text sizes through the helper, which need fonts (ui/test_text_layers.cpp).
add_dependencies(doodlebold_ui_tests test_plugin_text_layers test_plugin_old_text_layers doodlebold-plugin-host)
target_compile_definitions(doodlebold_ui_tests PRIVATE DOODLEBOLD_TEST_PLUGIN_DIR="${test_plugins}"
                           DOODLEBOLD_PLUGIN_HOST="$<TARGET_FILE:doodlebold-plugin-host>")
# The offscreen screens the UI tests run on, copied into the build folder: DOODLEBOLD_TEST_SCREEN names one (the tests' main),
# and nothing then reads the source tree.
set(ui_screens "${CMAKE_CURRENT_BINARY_DIR}/screens")
foreach(screen desktop-1920x1080 desktop-2880x1620 laptop-1280x720-at-150)
  configure_file(fixtures/screens/${screen}.json "${ui_screens}/${screen}.json" COPYONLY)
endforeach()
target_compile_definitions(doodlebold_ui_tests PRIVATE DOODLEBOLD_SCREENS_DIR="${ui_screens}")
# Eight shards run side by side; each gets its own home so the tests that reset settings never meet. DOODLEBOLD_UI_SHARD does the
# same on Windows, for the program a test starts too, which runs without gtest's sharding.
set(DOODLEBOLD_UI_SHARDS 8)
math(EXPR last_shard "${DOODLEBOLD_UI_SHARDS} - 1")
foreach(shard RANGE ${last_shard})
  set(home "${CMAKE_CURRENT_BINARY_DIR}/ui-shard-${shard}")
  file(MAKE_DIRECTORY "${home}")
  add_test(NAME doodlebold_ui_tests_${shard} COMMAND doodlebold_ui_tests)
  set_tests_properties(doodlebold_ui_tests_${shard} PROPERTIES LABELS ui ENVIRONMENT
    "QT_QPA_PLATFORM=offscreen;GTEST_TOTAL_SHARDS=${DOODLEBOLD_UI_SHARDS};GTEST_SHARD_INDEX=${shard};DOODLEBOLD_UI_SHARD=${shard};HOME=${home};XDG_CONFIG_HOME=${home}/config;XDG_DATA_HOME=${home}/data;XDG_CACHE_HOME=${home}/cache")
endforeach()
# The small-display tests (ui/test_small_display.cpp), which skip in the shards: a laptop's 1920 x 1080 screen at 150 %, which only
# the offscreen platform makes from a file, with the UI size at 75 %.
set(home "${CMAKE_CURRENT_BINARY_DIR}/ui-small-display")
file(MAKE_DIRECTORY "${home}")
# A skip fails the test: it means the screen wasn't made.
add_test(NAME doodlebold_ui_small_display COMMAND doodlebold_ui_tests --gtest_filter=SmallDisplay.*)
set_tests_properties(doodlebold_ui_small_display PROPERTIES LABELS ui FAIL_REGULAR_EXPRESSION "\\[  SKIPPED \\]" ENVIRONMENT
  "QT_QPA_PLATFORM=offscreen;DOODLEBOLD_TEST_SCREEN=laptop-1280x720-at-150.json;DOODLEBOLD_TEST_UI_SIZE=75;DOODLEBOLD_UI_SHARD=small-display;HOME=${home};XDG_CONFIG_HOME=${home}/config;XDG_DATA_HOME=${home}/data;XDG_CACHE_HOME=${home}/cache")
# The suites whose layouts follow the UI size most, again at 75 % on a 1920 x 1080 screen and at 150 % on a 2880 x 1620 one (as
# large for that size as 1920 x 1080 is at 100 %): the ones that found the faults a size other than 100 % brings.
set(ui_size_suites "UiSize.*:Theme.*:DoodleboldStyle.*:LayerPanel.*:ColorPanelTest.*:PanelSizesTest.*:ColorCardTest.*")
string(APPEND ui_size_suites ":WindowMarginsTest.*:MenuBarItems.*:DocumentTabs.*:DialogGlassTest.*:Toast.*:AboutTest.*")
string(APPEND ui_size_suites ":NavigatorPanel.*:BrushResourceRowsTest.*")
string(APPEND ui_size_suites ":QuickShapesAdjust.*:CanvasSizeDialogs.*:PanelLayoutTest.*:PanelDividerTest.*")
foreach(size_screen "75;desktop-1920x1080" "150;desktop-2880x1620")
  list(GET size_screen 0 size)
  list(GET size_screen 1 screen)
  set(home "${CMAKE_CURRENT_BINARY_DIR}/ui-at-${size}")
  file(MAKE_DIRECTORY "${home}")
  add_test(NAME doodlebold_ui_at_${size} COMMAND doodlebold_ui_tests --gtest_filter=${ui_size_suites})
  set_tests_properties(doodlebold_ui_at_${size} PROPERTIES LABELS ui ENVIRONMENT
    "QT_QPA_PLATFORM=offscreen;DOODLEBOLD_TEST_SCREEN=${screen}.json;DOODLEBOLD_TEST_UI_SIZE=${size};DOODLEBOLD_UI_SHARD=at-${size};HOME=${home};XDG_CONFIG_HOME=${home}/config;XDG_DATA_HOME=${home}/data;XDG_CACHE_HOME=${home}/cache")
endforeach()
# The UI tests that need OpenGL, which skip or check less in the shards: Qt's own Linux builds have none in the offscreen platform. On
# a virtual X display this entry starts itself, never the desktop's, with Mesa's software renderer. Only the tests whose names end in
# OnGl (ui/CanvasFrames.h): on that renderer the playback tests miss their wall-clock beats. The linux-ui-gl preset runs it.
# Without xvfb-run it fails there, rather than leave them out unseen.
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
  set(home "${CMAKE_CURRENT_BINARY_DIR}/ui-on-gl")
  file(MAKE_DIRECTORY "${home}")
  add_test(NAME doodlebold_ui_on_gl COMMAND xvfb-run -a -s "-screen 0 1920x1080x24"
           $<TARGET_FILE:doodlebold_ui_tests> --gtest_filter=*OnGl)
  # A skip fails the test: it means there was no OpenGL.
  set_tests_properties(doodlebold_ui_on_gl PROPERTIES LABELS ui-opengl FAIL_REGULAR_EXPRESSION "\\[  SKIPPED \\]" ENVIRONMENT
    "QT_QPA_PLATFORM=xcb;LIBGL_ALWAYS_SOFTWARE=1;DOODLEBOLD_UI_SHARD=on-gl;HOME=${home};XDG_CONFIG_HOME=${home}/config;XDG_DATA_HOME=${home}/data;XDG_CACHE_HOME=${home}/cache")
endif()
# On Windows the offscreen platform looks for fonts only in Qt's own lib/fonts, which Qt no longer ships, so the Text tool's font
# list held almost nothing and its tests skipped or failed: the UI tests read the system's fonts instead, as fontconfig gives them on
# Linux.
if(WIN32)
  file(TO_CMAKE_PATH "$ENV{WINDIR}/Fonts" windows_fonts)
  get_property(ui_tests DIRECTORY PROPERTY TESTS)
  list(FILTER ui_tests INCLUDE REGEX "^doodlebold_ui_")
  set_property(TEST ${ui_tests} APPEND PROPERTY ENVIRONMENT "QT_QPA_FONTDIR=${windows_fonts}")
endif()

if(DOODLEBOLD_BUILD_BENCHES)
  add_executable(doodlebold_transform_bench ui/transform_bench.cpp)
  target_link_libraries(doodlebold_transform_bench PRIVATE doodlebold_ui)
  doodlebold_set_warnings(doodlebold_transform_bench)

  add_executable(doodlebold_window_drag_bench ui/window_drag_bench.cpp)
  target_link_libraries(doodlebold_window_drag_bench PRIVATE doodlebold_ui)
  doodlebold_set_warnings(doodlebold_window_drag_bench)

  add_executable(doodlebold_stroke_view_bench ui/stroke_view_bench.cpp)
  target_link_libraries(doodlebold_stroke_view_bench PRIVATE doodlebold_ui)
  doodlebold_set_warnings(doodlebold_stroke_view_bench)

  add_executable(doodlebold_recorded_strokes_bench unit/recorded_strokes_bench.cpp)
  target_link_libraries(doodlebold_recorded_strokes_bench PRIVATE doodlebold_core)
  doodlebold_set_warnings(doodlebold_recorded_strokes_bench)
  add_test(NAME recorded_3k_strokes COMMAND doodlebold_recorded_strokes_bench --check ${CMAKE_CURRENT_SOURCE_DIR}/fixtures/recorded-3k-strokes.jsonl
           ${CMAKE_CURRENT_SOURCE_DIR}/fixtures/recorded-3k-tools.json)
  set_tests_properties(recorded_3k_strokes PROPERTIES LABELS speed-budget RUN_SERIAL TRUE)


  add_executable(doodlebold_stroke_speed_bench unit/stroke_speed_bench.cpp)
  target_link_libraries(doodlebold_stroke_speed_bench PRIVATE doodlebold_core)
  doodlebold_set_warnings(doodlebold_stroke_speed_bench)
  add_test(NAME stroke_speed_small_tips COMMAND doodlebold_stroke_speed_bench ${CMAKE_CURRENT_SOURCE_DIR}/fixtures/pen-sample.jsonl --small-tips)
  set_tests_properties(stroke_speed_small_tips PROPERTIES LABELS speed-budget RUN_SERIAL TRUE)

  add_executable(doodlebold_frame_store_bench unit/frame_store_bench.cpp)
  target_link_libraries(doodlebold_frame_store_bench PRIVATE doodlebold_core)
  doodlebold_set_warnings(doodlebold_frame_store_bench)

  # Renders one reference case to a PNG, by hand.
  add_executable(doodlebold_stamp_survey unit/stamp_survey.cpp)
  target_link_libraries(doodlebold_stamp_survey PRIVATE doodlebold_core Qt6::Gui)
  doodlebold_set_warnings(doodlebold_stamp_survey)

  add_executable(doodlebold_replay_case unit/replay_case.cpp)
  target_link_libraries(doodlebold_replay_case PRIVATE doodlebold_core)
  doodlebold_set_warnings(doodlebold_replay_case)

  # Research for a smaller 8-bit tile packing; links miniz itself, as FrameTileCodec.cpp does.
  add_executable(doodlebold_tile_codec_bench unit/tile_codec_bench.cpp)
  target_link_libraries(doodlebold_tile_codec_bench PRIVATE doodlebold_core doodlebold_miniz)
  doodlebold_set_warnings(doodlebold_tile_codec_bench)

  # Research for a lossless tile packing of Doodlebold's own (phase 1): sizes and times against today's packing.
  add_executable(doodlebold_lossless_tile_bench unit/lossless_tile_bench.cpp)
  target_link_libraries(doodlebold_lossless_tile_bench PRIVATE doodlebold_core)
  doodlebold_set_warnings(doodlebold_lossless_tile_bench)
  # The packings it times are the code under test: built as the library is (-O2), not as test code (-O1, above).
  target_compile_options(doodlebold_lossless_tile_bench PRIVATE "$<$<AND:$<CONFIG:RelWithDebInfo>,$<CXX_COMPILER_ID:GNU,Clang>>:-O2>")

  add_executable(doodlebold_tile_size_bench unit/tile_size_bench.cpp)
  target_link_libraries(doodlebold_tile_size_bench PRIVATE doodlebold_core)
  doodlebold_set_warnings(doodlebold_tile_size_bench)

  add_executable(doodlebold_new_canvas_bench ui/new_canvas_bench.cpp)
  target_link_libraries(doodlebold_new_canvas_bench PRIVATE doodlebold_ui)
  doodlebold_set_warnings(doodlebold_new_canvas_bench)
  add_executable(doodlebold_selection_pen_bench ui/selection_pen_bench.cpp)
  target_link_libraries(doodlebold_selection_pen_bench PRIVATE doodlebold_ui)
  doodlebold_set_warnings(doodlebold_selection_pen_bench)
  add_executable(doodlebold_opacity_drag_bench ui/opacity_drag_bench.cpp)
  target_link_libraries(doodlebold_opacity_drag_bench PRIVATE doodlebold_ui)
  doodlebold_set_warnings(doodlebold_opacity_drag_bench)
  add_executable(doodlebold_close_video_memory_probe ui/close_video_memory_probe.cpp)
  target_link_libraries(doodlebold_close_video_memory_probe PRIVATE doodlebold_ui)
  doodlebold_set_warnings(doodlebold_close_video_memory_probe)


  add_executable(doodlebold_big_canvas_bench unit/big_canvas_bench.cpp)
  target_link_libraries(doodlebold_big_canvas_bench PRIVATE doodlebold_core)
  doodlebold_set_warnings(doodlebold_big_canvas_bench)
  add_executable(doodlebold_undo_disk_bench unit/undo_disk_bench.cpp)
  target_link_libraries(doodlebold_undo_disk_bench PRIVATE doodlebold_core)
  doodlebold_set_warnings(doodlebold_undo_disk_bench)
endif()

# The brush pixels, the golden results (tools/README.md): every case painted again and compared with the checksums in
# fixtures/brush-pixels, to the bit. brush-pixels-all runs every case in parts, so a failure names its tools; one at a time, as each
# uses every core and the widest strokes hold up to about 2.6 GB. brush-pixels-subset is the part worth running before every commit:
# every tool at 200 px and at 1500 px over paint, two stabilizer sweeps, and every bristle tool's Round Bristle at 200 px.
# brush-pixels-cores paints every case again on 2 and on 4 threads, as machines with that many cores do: the pixels mustn't depend on
# it. In the same parts, each counting for the threads it paints on, so they run side by side where the jobs allow: 121 s with 8 jobs,
# 294 with 3. The four largest together, the most that 8 jobs allow, hold 2.8 GiB.
add_executable(doodlebold_brush_pixels unit/brush_pixels.cpp)
target_link_libraries(doodlebold_brush_pixels PRIVATE doodlebold_core)
target_compile_definitions(doodlebold_brush_pixels PRIVATE DOODLEBOLD_FIXTURE_DIR="${CMAKE_CURRENT_SOURCE_DIR}/fixtures")
doodlebold_set_warnings(doodlebold_brush_pixels)
# checksums.txt serves every platform; one that still paints differently can name its own (unit/brush_pixels.cpp).
set(DOODLEBOLD_BRUSH_PIXELS_CHECKSUMS "checksums.txt" CACHE STRING "The checksum file in tests/fixtures/brush-pixels to compare with")
set(brush_pixels_check doodlebold_brush_pixels --check ${CMAKE_CURRENT_SOURCE_DIR}/fixtures/brush-pixels
    --checksums ${DOODLEBOLD_BRUSH_PIXELS_CHECKSUMS} --out ${CMAKE_CURRENT_BINARY_DIR}/brush-pixels-differences)
set(brush_pixels_parts grid/pencil- grid/brush- grid/watercolor- grid/marker- grid/eraser- grid/blur- grid/smudge- grid/pixelart-
    grid/clone- forms/ stabilizer/ background/ recorded/ backlog/ settings/ bristles/)
# A case that no part takes would never be painted.
add_test(NAME brush_pixels_parts COMMAND doodlebold_brush_pixels --parts ${brush_pixels_parts})
set_tests_properties(brush_pixels_parts PROPERTIES LABELS "brush-pixels-all;brush-pixels-cores")
foreach(part IN LISTS brush_pixels_parts)
  string(REGEX REPLACE "[-/]$" "" name ${part})
  string(REPLACE "/" "_" name ${name})
  add_test(NAME brush_pixels_${name} COMMAND ${brush_pixels_check} --only ${part})
  set_tests_properties(brush_pixels_${name} PROPERTIES LABELS brush-pixels-all RUN_SERIAL TRUE)
endforeach()
set(subset_parts -200px-s4- -1500px-s4-painted stabilizer/recorded-c1-pencil stabilizer/recorded-c5-brush -200px-round-bristle)
set(subset_names 200px 1500px_painted stabilizer_pencil stabilizer_brush bristles)
foreach(part name IN ZIP_LISTS subset_parts subset_names)
  add_test(NAME brush_pixels_subset_${name} COMMAND ${brush_pixels_check} --only ${part})
  set_tests_properties(brush_pixels_subset_${name} PROPERTIES LABELS brush-pixels-subset RUN_SERIAL TRUE)
endforeach()
foreach(cores 2 4)
  foreach(part IN LISTS brush_pixels_parts)
    string(REGEX REPLACE "[-/]$" "" name ${part})
    string(REPLACE "/" "_" name ${name})
    add_test(NAME brush_pixels_on_${cores}_cores_${name} COMMAND ${brush_pixels_check} --only ${part} --cores ${cores})
    set_tests_properties(brush_pixels_on_${cores}_cores_${name} PROPERTIES LABELS brush-pixels-cores PROCESSORS ${cores})
  endforeach()
endforeach()

# The Python tools' own tests (among them the brush pictures no golden case paints) and the lints of the UI's theme tokens, the
# painting's maths and the tests' names.
find_package(Python3 3.10 COMPONENTS Interpreter)
if(Python3_FOUND)
  add_test(NAME tool_scripts COMMAND Python3::Interpreter -B -m unittest discover -s ${CMAKE_SOURCE_DIR}/tools/tests)
  add_test(NAME ui_theme_tokens COMMAND Python3::Interpreter -B ${CMAKE_SOURCE_DIR}/tools/lint_ui_theme_tokens.py)
  add_test(NAME painting_maths COMMAND Python3::Interpreter -B ${CMAKE_SOURCE_DIR}/tools/lint_painting_maths.py)
  add_test(NAME test_names COMMAND Python3::Interpreter -B ${CMAKE_SOURCE_DIR}/tools/lint_test_names.py)
  set_tests_properties(tool_scripts ui_theme_tokens painting_maths test_names PROPERTIES LABELS tool-scripts)
endif()
