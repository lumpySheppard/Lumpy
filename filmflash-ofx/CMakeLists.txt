cmake_minimum_required(VERSION 3.16)

# Universal (Apple silicon + Intel) by default on macOS. Must be set before project().
if(APPLE AND NOT CMAKE_OSX_ARCHITECTURES)
  set(CMAKE_OSX_ARCHITECTURES "arm64;x86_64" CACHE STRING "" FORCE)
endif()
set(CMAKE_OSX_DEPLOYMENT_TARGET "11.0" CACHE STRING "Minimum macOS")

project(FilmExposure VERSION 1.14.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Release)
endif()

find_package(Threads REQUIRED)
set(OFX_INCLUDE ${CMAKE_CURRENT_SOURCE_DIR}/../third_party/openfx/include)

add_library(flash_engine STATIC src/FlashEngine.cpp)
target_include_directories(flash_engine PUBLIC src ${CMAKE_CURRENT_SOURCE_DIR}/../shared)
set_target_properties(flash_engine PROPERTIES POSITION_INDEPENDENT_CODE ON
                                              CXX_VISIBILITY_PRESET hidden)
target_link_libraries(flash_engine PUBLIC Threads::Threads)

if(APPLE)
  set(OFX_ARCH_DIR MacOS)
elseif(WIN32)
  set(OFX_ARCH_DIR Win64)
else()
  set(OFX_ARCH_DIR Linux-x86-64)
endif()
set(BUNDLE_DIR ${CMAKE_BINARY_DIR}/FilmExposure.ofx.bundle)

add_library(FilmExposure MODULE src/FilmFlashPlugin.cpp)
target_include_directories(FilmExposure PRIVATE ${OFX_INCLUDE})
target_link_libraries(FilmExposure PRIVATE flash_engine)
set_target_properties(FilmExposure PROPERTIES
  PREFIX "" SUFFIX ".ofx"
  CXX_VISIBILITY_PRESET hidden
  VISIBILITY_INLINES_HIDDEN ON
  LIBRARY_OUTPUT_DIRECTORY ${BUNDLE_DIR}/Contents/${OFX_ARCH_DIR})
if(NOT MSVC)
  target_compile_options(FilmExposure PRIVATE -Wall -Wextra)
  target_compile_options(flash_engine PRIVATE -Wall -Wextra)
endif()
if(APPLE)
  configure_file(resources/Info.plist.in ${BUNDLE_DIR}/Contents/Info.plist @ONLY)
endif()

add_executable(flash_cli tools/flash_cli.cpp)
target_link_libraries(flash_cli PRIVATE flash_engine)
add_executable(encoding_check tools/encoding_check.cpp)
target_link_libraries(encoding_check PRIVATE flash_engine)
add_executable(motion_blur_check tools/motion_blur_check.cpp)
target_link_libraries(motion_blur_check PRIVATE flash_engine)
add_executable(frames_check tools/frames_check.cpp)
add_executable(follow_check tools/follow_check.cpp)
add_executable(crank_check tools/crank_check.cpp)
target_link_libraries(crank_check PRIVATE flash_engine)

if(NOT WIN32)
  add_executable(minihost ${CMAKE_CURRENT_SOURCE_DIR}/../ofx-testhost/minihost.cpp)
  target_include_directories(minihost PRIVATE ${OFX_INCLUDE})
  target_link_libraries(minihost PRIVATE ${CMAKE_DL_LIBS})
  enable_testing()
  set(FF $<TARGET_FILE:FilmExposure>)
  add_test(NAME log_curves COMMAND encoding_check)
  # Motion blur is a continuous smear, not a stack of whole frames.
  add_test(NAME motion_blur_is_continuous COMMAND motion_blur_check)
  # Hand crank: time only runs forward, the clip keeps its length, action speed
  # is 1 / crank speed; a frame between two source frames is the in-between
  # picture. Timing shift: lights streak one way, fading, and wrap or stop.
  add_test(NAME crank_and_timing_shift COMMAND crank_check)
  # Hand crank through the plugin, Smooth In-betweens: reads the frames either
  # side of the moment each frame was taken, the same picture whatever order
  # frames render in.
  add_test(NAME effect_hand_crank
           COMMAND minihost ${FF} synthetic 192 108 ${CMAKE_BINARY_DIR}/e_crank.rgb --context filter
                   --offset 8 --frames 32 --set timing=3 --set crankOn=1 --set crankSlowest=10
                   --set crankFastest=36 --set crankRandomness=0.7 --set crankFrames=1
                   --expect-fetches-above 1.5 --expect-no-failed-fetches --max-below 1.0)
  # ... and Real Frames (the default): the same picture in any order, every
  # frame got, nothing made up.
  add_test(NAME effect_hand_crank_real_frames
           COMMAND minihost ${FF} synthetic 192 108 ${CMAKE_BINARY_DIR}/e_crank_real.rgb --context filter
                   --offset 8 --frames 32 --set timing=3 --set crankOn=1 --set crankSlowest=10
                   --set crankFastest=36 --set crankRandomness=0.7 --set crankJolts=2
                   --expect-no-failed-fetches --max-below 1.0)
  # Real Frames are real: with the brightness left alone and no blur, every
  # frame the crank gives is exactly one of the clip's own frames, some shown
  # twice and some skipped (frames_check compares it with the clip passed
  # through untouched).
  add_test(NAME crank_real_frames_source
           COMMAND minihost ${FF} synthetic 192 108 ${CMAKE_BINARY_DIR}/e_crank_plain.rgb --context filter
                   --set timing=3 --sequential-only)
  add_test(NAME crank_real_frames_render
           COMMAND minihost ${FF} synthetic 192 108 ${CMAKE_BINARY_DIR}/e_crank_realonly.rgb --context filter
                   --offset 8 --frames 32 --set timing=3 --set crankOn=1 --set crankSlowest=10
                   --set crankFastest=36 --set crankCycle=8 --set crankJolts=2 --set crankExposure=0
                   --set motionBlur=0 --sequential-only)
  add_test(NAME crank_real_frames_are_real
           COMMAND frames_check ${CMAKE_BINARY_DIR}/e_crank_plain.rgb ${CMAKE_BINARY_DIR}/e_crank_realonly.rgb 192 108)
  set_tests_properties(crank_real_frames_source crank_real_frames_render PROPERTIES FIXTURES_SETUP realframes)
  set_tests_properties(crank_real_frames_are_real PROPERTIES FIXTURES_REQUIRED realframes)
  # True Speed: a camera cranked slow throughout (6 to 24 fps against 24,
  # about 15 on average) plays the whole clip fast from Start Frame and gets
  # through its 48 frames by about output frame 30, then holds the last
  # frame. The host reports the whole clip as the range, as Resolve does.
  add_test(NAME crank_true_speed_render
           COMMAND minihost ${FF} synthetic 192 108 ${CMAKE_BINARY_DIR}/e_crank_true.rgb --context filter
                   --whole-clip-range --set timing=3 --set crankOn=1 --set crankSlowest=6
                   --set crankFastest=24 --set crankCycle=12 --set crankClipLength=0 --set crankStartFrame=0
                   --set crankExposure=0 --set motionBlur=0 --sequential-only)
  add_test(NAME crank_true_speed_ends_early
           COMMAND frames_check ${CMAKE_BINARY_DIR}/e_crank_plain.rgb ${CMAKE_BINARY_DIR}/e_crank_true.rgb 192 108
                   --ends-between 26 34)
  set_tests_properties(crank_true_speed_render PROPERTIES FIXTURES_SETUP truespeed)
  set_tests_properties(crank_true_speed_ends_early PROPERTIES FIXTURES_REQUIRED "realframes;truespeed")
  # Shutter Sync follows the flash or the crank: the slower the camera (the
  # brighter the frame), the longer the streaks, doubling with each stop.
  # The trace of each render is checked frame by frame (follow_check).
  set(SYNC --set timingShift=0.3 --set shiftLength=20 --set shiftJitter=0)
  add_test(NAME shutter_sync_follows_crank
           COMMAND sh -c "FILMEXPOSURE_LOG=1 $0 \"$@\" 2> ${CMAKE_BINARY_DIR}/sync_crank.log"
                   $<TARGET_FILE:minihost> ${FF} synthetic 192 108 ${CMAKE_BINARY_DIR}/e_sync_crank.rgb --context filter
                   --offset 8 --frames 32 --set timing=3 --set crankOn=1 --set crankSlowest=6 --set crankFastest=40
                   --set crankCycle=8 --set crankClipLength=1 ${SYNC} --set shiftFollows=2 --sequential-only --max-below 1.0)
  add_test(NAME shutter_sync_follows_crank_check
           COMMAND follow_check ${CMAKE_BINARY_DIR}/sync_crank.log 20 1 --both-ways)
  add_test(NAME shutter_sync_follows_flash
           COMMAND sh -c "FILMEXPOSURE_LOG=1 $0 \"$@\" 2> ${CMAKE_BINARY_DIR}/sync_flash.log"
                   $<TARGET_FILE:minihost> ${FF} synthetic 192 108 ${CMAKE_BINARY_DIR}/e_sync_flash.rgb --context filter
                   --frames 40 --set timing=1 --set flashLength=16 --set speedRamp=16 --set spareHandles=8
                   ${SYNC} --set shiftFollows=1 --set shiftFollowAmount=0.5 --sequential-only --max-below 1.0)
  add_test(NAME shutter_sync_follows_flash_check
           COMMAND follow_check ${CMAKE_BINARY_DIR}/sync_flash.log 20 0.5 --grows)
  add_test(NAME shutter_sync_follows_nothing
           COMMAND sh -c "FILMEXPOSURE_LOG=1 $0 \"$@\" 2> ${CMAKE_BINARY_DIR}/sync_none.log"
                   $<TARGET_FILE:minihost> ${FF} synthetic 192 108 ${CMAKE_BINARY_DIR}/e_sync_none.rgb --context filter
                   --offset 8 --frames 32 --set timing=3 --set crankOn=1 --set crankSlowest=6 ${SYNC}
                   --sequential-only --max-below 1.0)
  add_test(NAME shutter_sync_follows_nothing_check
           COMMAND follow_check ${CMAKE_BINARY_DIR}/sync_none.log 20 1 --fixed)
  set_tests_properties(shutter_sync_follows_crank PROPERTIES FIXTURES_SETUP synccrank)
  set_tests_properties(shutter_sync_follows_crank_check PROPERTIES FIXTURES_REQUIRED synccrank)
  set_tests_properties(shutter_sync_follows_flash PROPERTIES FIXTURES_SETUP syncflash)
  set_tests_properties(shutter_sync_follows_flash_check PROPERTIES FIXTURES_REQUIRED syncflash)
  set_tests_properties(shutter_sync_follows_nothing PROPERTIES FIXTURES_SETUP syncnone)
  set_tests_properties(shutter_sync_follows_nothing_check PROPERTIES FIXTURES_REQUIRED syncnone)
  # Set Start Here puts the current frame into Start Frame.
  add_test(NAME crank_set_start_here
           COMMAND minihost ${FF} synthetic 192 108 ${CMAKE_BINARY_DIR}/e_crank_start.rgb --context filter
                   --set timing=3 --press setCrankStartHere@17 --expect crankStartFrame=17)
  # Jolts: the hand catches now and then (a frame flares, the action leaps).
  # Every frame the same in any render order, no NaN; and applying Crank
  # Preset turns the crank on and sets its controls.
  add_test(NAME effect_hand_crank_jolts
           COMMAND minihost ${FF} synthetic 192 108 ${CMAKE_BINARY_DIR}/e_crank_jolts.rgb --context filter
                   --offset 8 --frames 32 --set timing=3 --set crankOn=1 --set crankJolts=2.5 --set crankJoltSpeed=4
                   --set crankJoltRecovery=2 --set crankCycle=4 --max-below 1.0)
  # Holds: the hand settles at one speed now and then (here as often and as
  # short as the controls allow, so the short test clip has some). Every
  # frame the same in any render order, no NaN, in both Clip Lengths; and
  # with the brightness and blur left alone, every frame a real one.
  add_test(NAME effect_hand_crank_holds
           COMMAND minihost ${FF} synthetic 192 108 ${CMAKE_BINARY_DIR}/e_crank_holds.rgb --context filter
                   --whole-clip-range --set timing=3 --set crankOn=1 --set crankSlowest=8 --set crankFastest=40
                   --set crankHolds=30 --set crankHoldLength=8 --set crankJolts=1 --set crankStartFrame=0
                   --max-below 1.0)
  add_test(NAME effect_hand_crank_holds_keep_length
           COMMAND minihost ${FF} synthetic 192 108 ${CMAKE_BINARY_DIR}/e_crank_holds_keep.rgb --context filter
                   --offset 8 --frames 32 --set timing=3 --set crankOn=1 --set crankSlowest=8
                   --set crankClipLength=1 --set crankHolds=30 --set crankHoldLength=8 --max-below 1.0)
  add_test(NAME crank_holds_render
           COMMAND minihost ${FF} synthetic 192 108 ${CMAKE_BINARY_DIR}/e_crank_holds_real.rgb --context filter
                   --whole-clip-range --set timing=3 --set crankOn=1 --set crankSlowest=8 --set crankFastest=40
                   --set crankHolds=30 --set crankHoldLength=8 --set crankStartFrame=0 --set crankExposure=0
                   --set motionBlur=0 --sequential-only)
  add_test(NAME crank_holds_are_real
           COMMAND frames_check ${CMAKE_BINARY_DIR}/e_crank_plain.rgb ${CMAKE_BINARY_DIR}/e_crank_holds_real.rgb 192 108)
  set_tests_properties(crank_holds_render PROPERTIES FIXTURES_SETUP holdsframes)
  set_tests_properties(crank_holds_are_real PROPERTIES FIXTURES_REQUIRED "realframes;holdsframes")
  add_test(NAME hand_crank_preset
           COMMAND minihost ${FF} synthetic 192 108 ${CMAKE_BINARY_DIR}/e_crank_preset.rgb --context filter
                   --set timing=3 --set crankPreset=2 --press applyCrankPreset@0
                   --expect crankOn=1 --expect crankSlowest=4 --expect crankJolts=1.5 --expect crankFastest=48
                   --expect crankJoltRecovery=1 --expect crankNormal=24 --max-below 1.0)
  # With Clip Length on Keep Length the preset has its own values.
  add_test(NAME hand_crank_preset_keep_length
           COMMAND minihost ${FF} synthetic 192 108 ${CMAKE_BINARY_DIR}/e_crank_preset_keep.rgb --context filter
                   --set timing=3 --set crankClipLength=1 --set crankPreset=2 --press applyCrankPreset@0
                   --expect crankOn=1 --expect crankSlowest=8 --expect crankJolts=3.5 --expect crankCycle=3
                   --max-below 1.0)
  # Keep Length keeps the clip's length with a lopsided range: Fastest is
  # set for it (3 fps balanced by 45), so the crank stays near each frame
  # and reads no further than the handles there are.
  add_test(NAME effect_hand_crank_keep_length
           COMMAND minihost ${FF} synthetic 192 108 ${CMAKE_BINARY_DIR}/e_crank_keep.rgb --context filter
                   --offset 8 --frames 32 --set timing=3 --set crankOn=1 --set crankSlowest=3
                   --set crankFastest=12 --set crankClipLength=1 --expect-no-failed-fetches --max-below 1.0)
  # Show Diagnostics on the hand crank, with its TIME line: every frame
  # renders and nothing comes out as NaN. (One pass only: the times drawn on
  # the picture differ from run to run, so two renders can't be compared.)
  add_test(NAME effect_hand_crank_diagnostics
           COMMAND minihost ${FF} synthetic 192 108 ${CMAKE_BINARY_DIR}/e_crank_diag.rgb --context filter
                   --offset 8 --frames 16 --set timing=3 --set crankOn=1 --set diagnostics=1
                   --expect-no-failed-fetches --sequential-only)
  # ... on top of a run-out, on log footage.
  add_test(NAME effect_hand_crank_with_run_out
           COMMAND minihost ${FF} synthetic 192 108 ${CMAKE_BINARY_DIR}/e_crank_out.rgb --context filter
                   --frames 40 --set timing=1 --set flashLength=16 --set speedRamp=16 --set spareHandles=8
                   --set crankOn=1 --set crankFrames=1 --set encoding=5 --expect-mean-above 39:0.6
                   --expect-fetches-above 1.5)
  add_test(NAME effect_hand_crank_real_frames_with_run_out
           COMMAND minihost ${FF} synthetic 192 108 ${CMAKE_BINARY_DIR}/e_crank_out_real.rgb --context filter
                   --frames 40 --set timing=1 --set flashLength=16 --set speedRamp=16 --set spareHandles=8
                   --set crankOn=1 --set encoding=5 --expect-mean-above 39:0.6)
  # A crank that is always slow (3 to 12 fps against 24): brighter and
  # blurred, without running off the end of the clip.
  add_test(NAME effect_hand_crank_always_slow
           COMMAND minihost ${FF} synthetic 192 108 ${CMAKE_BINARY_DIR}/e_crank_slow.rgb --context filter
                   --offset 8 --frames 32 --set timing=3 --set crankOn=1 --set crankSlowest=3
                   --set crankFastest=12 --expect-mean-above 16:0.55 --expect-no-failed-fetches --max-below 1.0)
  # Reset Hand Crank puts the controls back.
  add_test(NAME hand_crank_reset
           COMMAND minihost ${FF} synthetic 192 108 ${CMAKE_BINARY_DIR}/e_crank_reset.rgb --context filter
                   --set timing=3 --set crankOn=1 --set crankSlowest=5 --set crankCycle=90 --press resetCrank@0
                   --expect crankOn=0 --expect crankSlowest=12 --expect crankCycle=24
                   --expect-identity-at 0:Source --expect-identity-at 30:Source)
  # Timing Off with everything at 0 leaves the clip alone.
  add_test(NAME effect_off_is_identity
           COMMAND minihost ${FF} synthetic 192 108 ${CMAKE_BINARY_DIR}/e_off.rgb --context filter
                   --set timing=3 --expect-identity-at 0:Source --expect-identity-at 30:Source)
  # Timing shift with jitter and shake, as an effect and inside the transition.
  add_test(NAME effect_timing_shift
           COMMAND minihost ${FF} synthetic 192 108 ${CMAKE_BINARY_DIR}/e_shift.rgb --context filter
                   --set timing=3 --set timingShift=0.3 --set shiftJitter=1 --set shiftShake=3 --max-below 1.0)
  # Streak presets set the Timing Shift controls; Crisp Lines is also what the
  # controls start at, so applying it gives the same picture as just turning
  # Timing Shift up to 0.15.
  add_test(NAME timing_shift_preset
           COMMAND minihost ${FF} synthetic 192 108 ${CMAKE_BINARY_DIR}/e_preset.rgb --context filter
                   --set timing=3 --set shiftPreset=1 --press applyShiftPreset@0
                   --expect shiftLength=70 --expect shiftGhost=0.15 --expect timingShift=0.4 --max-below 1.0)
  add_test(NAME timing_shift_crisp_a
           COMMAND minihost ${FF} synthetic 192 108 ${CMAKE_BINARY_DIR}/e_crisp_a.rgb --context filter
                   --set timing=3 --set timingShift=0.15 --sequential-only)
  add_test(NAME timing_shift_crisp_b
           COMMAND minihost ${FF} synthetic 192 108 ${CMAKE_BINARY_DIR}/e_crisp_b.rgb --context filter
                   --set timing=3 --set shiftLength=77 --set shiftGhost=0.5 --set shiftPreset=0
                   --press applyShiftPreset@0 --expect shiftLength=30 --sequential-only)
  add_test(NAME timing_shift_crisp_is_the_default
           COMMAND ${CMAKE_COMMAND} -E compare_files ${CMAKE_BINARY_DIR}/e_crisp_a.rgb ${CMAKE_BINARY_DIR}/e_crisp_b.rgb)
  set_tests_properties(timing_shift_crisp_is_the_default PROPERTIES DEPENDS "timing_shift_crisp_a;timing_shift_crisp_b")
  add_test(NAME transition_timing_shift
           COMMAND minihost ${FF} synthetic 192 108 ${CMAKE_BINARY_DIR}/t_shift.rgb --context transition
                   --set timingShift=0.25 --set shiftDirection=1 --set encoding=5 --expect-mean-above 23:0.6)
  # Transition, defaults: untouched at both ends, near white at the cut, never clipped.
  add_test(NAME transition_defaults
           COMMAND minihost ${FF} synthetic 192 108 ${CMAKE_BINARY_DIR}/t_default.rgb --context transition
                   --expect-identity-at 0:SourceFrom --expect-identity-at 47:SourceTo
                   --expect-mean-above 23:0.85 --expect-mean-below 5:0.75 --max-below 1.0)
  # A brutal 14-stop peak (18 with uneven exposure) with everything on: it gets
  # as close to white as floats can tell apart, but never past it.
  add_test(NAME transition_extreme
           COMMAND minihost ${FF} synthetic 192 108 ${CMAKE_BINARY_DIR}/t_extreme.rgb --context transition
                   --set peak=14 --set hold=0.3 --set fog=2 --set halation=3 --set leak=3
                   --set unevenness=4 --set flicker=2 --set cutSoftness=0.2 --set seed=9
                   --expect-identity-at 0:SourceFrom --expect-identity-at 47:SourceTo --max-below 1.0000001)
  # Scene-referred input (DaVinci Intermediate).
  add_test(NAME transition_davinci_intermediate
           COMMAND minihost ${FF} synthetic 192 108 ${CMAKE_BINARY_DIR}/t_di.rgb --context transition
                   --set encoding=5 --expect-identity-at 0:SourceFrom --expect-identity-at 47:SourceTo
                   --expect-mean-above 23:0.6)
  # The transition is flash-only (Resolve gives transitions only the current
  # frame): it never reads other times, even with clips that have handles.
  add_test(NAME transition_reads_current_frame_only
           COMMAND minihost ${FF} synthetic 192 108 ${CMAKE_BINARY_DIR}/t_cur.rgb --context transition
                   --offset 12 --frames 24
                   --expect-identity-at 0:SourceFrom --expect-identity-at 23:SourceTo --max-below 1.0)
  add_test(NAME effect_motion_blur
           COMMAND minihost ${FF} synthetic 192 108 ${CMAKE_BINARY_DIR}/e_blur.rgb --context filter
                   --set timing=0 --set flash=3 --set motionBlur=1 --expect-fetches-above 2 --max-below 1.0)
  # Exposure modes, on a log encoding: untouched outside the flash, brighter
  # inside, deterministic. Gain on log must be able to go past 1.0 (no clip).
  add_test(NAME transition_gain_on_logc3
           COMMAND minihost ${FF} synthetic 192 108 ${CMAKE_BINARY_DIR}/t_gain.rgb --context transition
                   --set encoding=7 --set exposureMode=1 --set peak=4
                   --expect-identity-at 0:SourceFrom --expect-identity-at 47:SourceTo --expect-mean-above 23:0.7)
  add_test(NAME transition_gamma_rec709
           COMMAND minihost ${FF} synthetic 192 108 ${CMAKE_BINARY_DIR}/t_gamma.rgb --context transition
                   --set exposureMode=2 --expect-identity-at 0:SourceFrom --expect-identity-at 47:SourceTo
                   --expect-mean-above 23:0.8 --max-below 1.0000001)
  add_test(NAME transition_film_on_slog3
           COMMAND minihost ${FF} synthetic 192 108 ${CMAKE_BINARY_DIR}/t_slog3.rgb --context transition
                   --set encoding=9 --expect-identity-at 0:SourceFrom --expect-identity-at 47:SourceTo
                   --expect-mean-above 23:0.6)
  # As an effect with keyframed Flash: 0 leaves the clip alone; a big flash brightens without clipping.
  add_test(NAME effect_zero_is_identity
           COMMAND minihost ${FF} synthetic 192 108 ${CMAKE_BINARY_DIR}/e_zero.rgb --context filter
                   --set timing=0 --expect-identity-at 0:Source --expect-identity-at 30:Source)
  add_test(NAME effect_flash
           COMMAND minihost ${FF} synthetic 192 108 ${CMAKE_BINARY_DIR}/e_flash.rgb --context filter
                   --set timing=0 --set flash=9 --expect-mean-above 10:0.85 --max-below 1.0)
  # Run-out on the outgoing clip: clean until the last 16 frames, peak on the
  # last frame, speed-up reading at most 8 frames past the clip's end.
  add_test(NAME effect_run_out
           COMMAND minihost ${FF} synthetic 192 108 ${CMAKE_BINARY_DIR}/e_out.rgb --context filter
                   --frames 40 --set timing=1 --set flashLength=16 --set speedRamp=16 --set spareHandles=8
                   --expect-identity-at 0:Source --expect-identity-at 23:Source --expect-identity-at 24:Source
                   --expect-mean-above 39:0.8 --expect-fetches-above 1.3 --expect-no-failed-fetches --max-below 1.0)
  # Speed Ramp longer than the flash: the action speeds up before the flash
  # starts (frames 8-23 differ from the source), and stays inside the handles.
  add_test(NAME effect_run_out_long_ramp
           COMMAND minihost ${FF} synthetic 192 108 ${CMAKE_BINARY_DIR}/e_ramp.rgb --context filter
                   --frames 40 --set timing=1 --set flashLength=16 --set speedRamp=32 --set spareHandles=8
                   --expect-identity-at 0:Source --expect-identity-at 7:Source
                   --expect-fetches-above 1.3 --expect-no-failed-fetches)
  # The clip's source runs 0-47 but the edit ends at 30: Set Cut Here at 30
  # puts the run-out's peak there, reads into the real frames after it, and
  # leaves frames past the cut alone.
  add_test(NAME effect_run_out_cut_here
           COMMAND minihost ${FF} synthetic 192 108 ${CMAKE_BINARY_DIR}/e_cut.rgb --context filter
                   --set timing=1 --set flashLength=12 --set speedRamp=16 --set spareHandles=10
                   --whole-clip-range --press setCutHere@30 --expect cutFrame=30
                   --expect-identity-at 0:Source --expect-identity-at 14:Source --expect-identity-at 31:Source
                   --expect-identity-at 47:Source --expect-mean-above 30:0.8 --expect-fetches-above 1.2
                   --expect-no-failed-fetches)
  # Without Set Cut Here, a run-out on a 20-40 edit of a 0-47 clip peaks at
  # the source's end (47), outside the edit: the edit is untouched. This is
  # what Cut Frame is for.
  add_test(NAME effect_run_out_without_cut_frame
           COMMAND minihost ${FF} synthetic 192 108 ${CMAKE_BINARY_DIR}/e_nocut.rgb --context filter
                   --offset 0 --frames 20 --whole-clip-range --set timing=1 --set flashLength=12
                   --set speedRamp=16 --expect-identity-at 0:Source --expect-identity-at 19:Source)
  add_test(NAME effect_run_up_cut_here
           COMMAND minihost ${FF} synthetic 192 108 ${CMAKE_BINARY_DIR}/e_cutup.rgb --context filter
                   --set timing=2 --set flashLength=12 --set speedRamp=16 --set spareHandles=10
                   --whole-clip-range --press setCutHere@16 --expect cutFrame=16
                   --expect-identity-at 15:Source --expect-identity-at 32:Source --expect-mean-above 16:0.8
                   --expect-fetches-above 1.2 --expect-no-failed-fetches)
  # Run-up on the incoming clip: peak on the first frame, clean from frame 16,
  # reading at most 8 frames before the clip's start.
  add_test(NAME effect_run_up
           COMMAND minihost ${FF} synthetic 192 108 ${CMAKE_BINARY_DIR}/e_up.rgb --context filter
                   --offset 8 --frames 40 --set timing=2 --set flashLength=16 --set speedRamp=16 --set spareHandles=8
                   --expect-identity-at 15:Source --expect-identity-at 39:Source --expect-mean-above 0:0.8
                   --expect-fetches-above 1.3 --expect-no-failed-fetches --max-below 1.0)
endif()
