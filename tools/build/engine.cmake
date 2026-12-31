# Common title sources. Both production clients compile these same paths.
# Add new gameplay, rules, session and save logic here. Only rendering, native
# services and SDK-specific generated translations belong in platform files.
# The two groups retain the existing minimal Windows target's source selection.
list(APPEND RINKSIDE_CORE_SOURCES
    offline/franchise/career_init_guard.cpp
    offline/franchise/list_guard.cpp

    offline/mods/mods.cpp

    offline/rosters/player_type_guard.cpp
    offline/rosters/roster_upgrade.cpp

    online/client/gm-connected/team_source_guards.cpp

    online/client/lobby/lobby_pictures.cpp

    online/client/match/afk_kick.cpp
    online/client/match/camera_side.cpp
    online/client/match/component_guards.cpp
    online/client/match/forfeit.cpp
    online/client/match/goal_camera.cpp
    online/client/match/live_score.cpp
    online/client/match/scorer_banner.cpp
    online/client/match/vote_kick.cpp
    online/client/match/waiting_players.cpp

    online/client/profile/account.cpp
    online/client/profile/level_card.cpp
    online/client/profile/name_tag_hooks.cpp
    online/client/profile/name_tags.cpp

    online/client/social/chat.cpp
    online/client/social/chat_filter.cpp
    online/client/social/chat_hooks.cpp

    shared/app/language.cpp

    shared/diagnostics/cp_prof.cpp
    shared/diagnostics/test_events.cpp

    shared/frontend/apt_trace.cpp
    shared/frontend/favorite_schedule.cpp
    shared/frontend/favorite_team_probe.cpp
    shared/frontend/service_guard.cpp

    shared/gameplay/anim_object_guard.cpp
    shared/gameplay/animation_blend.cpp
    shared/gameplay/skater_overall.cpp

    shared/media/womens_commentary.cpp

    shared/performance/perf_mode.cpp

    shared/runtime/guard_patches.cpp
)

list(APPEND RINKSIDE_GAME_SOURCES
    offline/franchise/career_roster.cpp
    offline/franchise/bagm32.cpp
    offline/franchise/fantasy_draft_check.cpp
    # Be a GM Live Start: the real season so far (documentation/game/bagm-32-teams.md).
    offline/franchise/live_data.cpp
    offline/franchise/live_league.cpp
    offline/franchise/live_start.cpp

    offline/presentation/referee.cpp
    offline/presentation/referee_voice.cpp
    offline/pwhl/jailbreak.cpp
    offline/pwhl/pwhl.cpp

    offline/pwhl/rinksave/upgrade.cpp

    offline/pwhl/save_convert.cpp
    offline/pwhl/save_migration.cpp

    offline/rosters/save_migration.cpp

    online/client/diagnostics/desync_trace.cpp
    online/client/diagnostics/probe.cpp
    online/client/diagnostics/probe_digest.cpp
    online/client/diagnostics/probe_lcg.cpp

    online/client/gm-connected/gmc32.cpp
    online/client/gm-connected/gmc_fixes.cpp
    online/client/gm-connected/gmc_ice.cpp
    online/client/gm-connected/gmc_members.cpp
    online/client/gm-connected/gmc_period.cpp
    online/client/gm-connected/gmc_team_select.cpp
    online/client/gm-connected/gmc_trace.cpp
    online/client/gm-connected/league_transport.cpp

    online/client/hut/auction_prices.cpp
    online/client/hut/hut_squad_reload.cpp
    online/client/hut/hut_boosts.cpp
    online/client/hut/hut_coins.cpp
    online/client/hut/hut_favorite.cpp
    online/client/hut/hut_goalie.cpp
    online/client/hut/hut_legacy.cpp
    online/client/hut/hut_store.cpp
    online/client/hut/online_lineup.cpp
    online/client/hut/uniforms.cpp

    online/client/lobby/club_format.cpp
    online/client/lobby/lobby_positions.cpp
    online/client/lobby/session_settings.cpp

    online/client/match/fight_rules.cpp
    online/client/match/match_rules.cpp
    online/client/match/period_length.cpp
    online/client/match/roster_sync.cpp
    online/client/match/private_roster.cpp
    online/client/match/solo_practice.cpp
    online/client/match/team_play_lines.cpp
    online/client/match/three_on_three.cpp
    online/client/match/tuner_check.cpp

    online/client/netplay/det_clock.cpp
    online/client/netplay/det_log2.cpp
    online/client/netplay/display_lag.cpp
    online/client/netplay/input_queue_room.cpp
    online/client/netplay/netplay.cpp
    online/client/netplay/netplay_hooks.cpp
    online/client/netplay/sim_camera_gate.cpp
    online/client/netplay/sim_rng.cpp
    online/client/netplay/sim_sync_jobs.cpp
    online/client/netplay/story_barrier.cpp
    online/client/netplay/sync_vote.cpp
    online/client/netplay/team_rate.cpp
    online/client/netplay/versus_pace.cpp
    online/client/netplay/versus_phase.cpp
    online/client/netplay/versus_repeat.cpp

    online/client/network/datagrams.cpp
    online/client/network/direct_path.cpp
    online/client/network/live_imports.cpp
    online/client/network/online.cpp
    online/client/network/tunnel_reuse.cpp
    online/client/network/version_refusal.cpp
    online/client/network/xnet.cpp

    online/client/profile/konami.cpp
    online/client/profile/otp_card.cpp
    online/client/profile/sign_in.cpp

    online/client/social/friends_invites.cpp
    online/client/social/local_guests.cpp
    online/client/social/voice.cpp

    online/client/spectating/ai_agents.cpp
    online/client/spectating/c1_capture.cpp
    online/client/spectating/event_memory.cpp
    online/client/spectating/late_start.cpp
    online/client/spectating/midjoin.cpp
    online/client/spectating/midjoin_controls.cpp
    online/client/spectating/midjoin_leave.cpp
    online/client/spectating/midjoin_pro.cpp
    online/client/spectating/midjoin_probe.cpp
    online/client/spectating/midjoin_report.cpp
    online/client/spectating/midjoin_scouting.cpp
    online/client/spectating/midjoin_tags.cpp
    online/client/spectating/midjoin_teams.cpp
    online/client/spectating/team_lines.cpp
    online/client/spectating/observer.cpp
    online/client/spectating/observer_alias.cpp
    online/client/spectating/observer_camera.cpp
    online/client/spectating/observer_feed.cpp
    online/client/spectating/observer_join.cpp
    online/client/spectating/observer_session.cpp
    online/client/spectating/observer_versus.cpp
    online/client/spectating/observer_walk.cpp
    online/client/spectating/overlay_clock.cpp
    online/client/spectating/seat_request.cpp
    online/client/spectating/spectate_remote.cpp
    online/client/spectating/spectate_ui.cpp
    online/client/spectating/team_records.cpp

    online/client/ui/seasons_menu.cpp

    shared/diagnostics/camera_probe.cpp
    shared/diagnostics/dev_bench_seed.cpp
    shared/diagnostics/job_watchdog.cpp

    shared/frontend/branding_assets.cpp
    shared/frontend/ice_partners.cpp
    shared/frontend/modern_team_assets.cpp

    shared/gameplay/arcade_threes.cpp
    shared/gameplay/threes_score.cpp
    shared/gameplay/camera_director_lock.cpp
    shared/gameplay/goalie_interference.cpp
    shared/gameplay/hybrid_icing.cpp
    shared/gameplay/overtime.cpp
    shared/gameplay/pro_unlocks.cpp
    shared/gameplay/camera_spring.cpp
    shared/gameplay/shootout_camera.cpp

    shared/input/pad_activity.cpp
    shared/input/pad_tuning.cpp
    shared/input/ps_buttons.cpp

    shared/media/movie_shutdown.cpp
    shared/media/threes_wipe.cpp

    shared/profile/profile.cpp
    shared/profile/save_guard.cpp

    shared/rosters/guest_roster.cpp

    shared/runtime/ai_tuning_guard.cpp
    shared/runtime/contact_stack_guard.cpp
    shared/runtime/freelist_lock.cpp
    shared/runtime/heap_guard.cpp
    shared/runtime/heap_overflow.cpp
    shared/runtime/menu_lock_order.cpp
    shared/runtime/script_stack_guard.cpp
)

# Keep rounding identical across architectures for hybrid icing decisions
# and the velocity and position limits on the first strides after a Threes reset.
set_source_files_properties(shared/gameplay/hybrid_icing.cpp shared/gameplay/arcade_threes.cpp PROPERTIES
    COMPILE_OPTIONS "$<$<CXX_COMPILER_ID:AppleClang,Clang,GNU>:-ffp-contract=off>")

# The SDK sets source options during setup. Append afterwards, and only to
# generated code so the mapping cannot affect host math or the renderer.
function(rinkside_guest_math)
    if(REXGLUE_ENTRYPOINT_GENERATED_SOURCES)
        set_property(SOURCE ${REXGLUE_ENTRYPOINT_GENERATED_SOURCES} APPEND PROPERTY
            COMPILE_OPTIONS -include "${CMAKE_CURRENT_SOURCE_DIR}/online/client/netplay/det_log2.h")
    endif()
endfunction()


# The client and both league servers use the same ranges, shares and attribute slots.
set(skater_table "${CMAKE_CURRENT_SOURCE_DIR}/tools/content/skater-overall.csv")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${skater_table}")
file(STRINGS "${skater_table}" skater_rows)
set(skater_data "")
foreach(row IN LISTS skater_rows)
    string(APPEND skater_data "{${row}},\n")
endforeach()
file(CONFIGURE OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/skater_categories.inc" CONTENT "${skater_data}" @ONLY)
set_property(SOURCE shared/gameplay/skater_overall.cpp APPEND PROPERTY INCLUDE_DIRECTORIES "${CMAKE_CURRENT_BINARY_DIR}")
