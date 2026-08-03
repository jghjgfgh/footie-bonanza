#include "footie/core/tuning.h"

#include <algorithm>
#include <cstdio>
#include <filesystem>

extern "C" {
#include <lauxlib.h>
#include <lua.h>
#include <lualib.h>
}

#include "footie/core/hash.h"
#include "footie/core/log.h"
#include "footie/core/paths.h"

namespace fb {
namespace {

void readInt(lua_State* L, const char* key, int& out);

namespace fs = std::filesystem;

// Reads `key` from the table on top of the stack. Missing keys leave the
// destination alone, so a tuning file may specify only the values it cares
// about and picks up defaults for the rest.
bool readFloat(lua_State* L, const char* key, float& out) {
    lua_getfield(L, -1, key);
    const bool ok = lua_isnumber(L, -1) != 0;
    if (ok) out = static_cast<float>(lua_tonumber(L, -1));
    lua_pop(L, 1);
    return ok;
}

bool readTicks(lua_State* L, const char* key, TickCount& out) {
    lua_getfield(L, -1, key);
    const bool ok = lua_isnumber(L, -1) != 0;
    if (ok) {
        const lua_Number value = lua_tonumber(L, -1);
        out = value < 0.0 ? 0u : static_cast<TickCount>(value);
    }
    lua_pop(L, 1);
    return ok;
}

void readMovement(lua_State* L, MovementTuning& t) {
    readFloat(L, "walk_speed", t.walkSpeed);
    readFloat(L, "sprint_speed", t.sprintSpeed);
    readFloat(L, "speed_per_stat_point", t.speedPerStatPoint);
    readFloat(L, "acceleration", t.acceleration);
    readFloat(L, "deceleration", t.deceleration);
    readFloat(L, "turn_rate_degrees", t.turnRateDegrees);
    readFloat(L, "carrier_speed_scale", t.carrierSpeedScale);
    readFloat(L, "charge_speed_scale", t.chargeSpeedScale);
    readFloat(L, "receiving_move_scale", t.receivingMoveScale);
    readTicks(L, "dodge_ticks", t.dodgeTicks);
    readFloat(L, "dodge_speed", t.dodgeSpeed);
    readTicks(L, "dodge_iframes", t.dodgeIFrames);
    readTicks(L, "dodge_cooldown_ticks", t.dodgeCooldownTicks);
}

void readBall(lua_State* L, BallTuning& t) {
    readFloat(L, "radius", t.radius);
    readFloat(L, "restitution", t.restitution);
    readFloat(L, "rolling_friction", t.rollingFriction);
    readFloat(L, "gravity", t.gravity);

    readFloat(L, "capture_radius", t.captureRadius);
    readFloat(L, "capture_cone_degrees", t.captureConeDegrees);
    readFloat(L, "trap_speed_threshold", t.trapSpeedThreshold);
    readFloat(L, "intercept_speed_threshold", t.interceptSpeedThreshold);
    readTicks(L, "trapping_ticks", t.trappingTicks);
    readFloat(L, "dribble_distance", t.dribbleDistance);
    readFloat(L, "dribble_spring", t.dribbleSpring);
    readFloat(L, "dribble_damping", t.dribbleDamping);
    readTicks(L, "possession_cooldown_ticks", t.possessionCooldownTicks);

    readFloat(L, "pass_speed", t.passSpeed);
    readFloat(L, "pass_speed_per_power", t.passSpeedPerPower);
    readFloat(L, "lob_apex_height", t.lobApexHeight);
    readFloat(L, "lob_flight_seconds", t.lobFlightSeconds);
    readFloat(L, "perfect_pass_speed_scale", t.perfectPassSpeedScale);

    readFloat(L, "shot_speed_min", t.shotSpeedMin);
    readFloat(L, "shot_speed_max", t.shotSpeedMax);
    readFloat(L, "shot_speed_per_power", t.shotSpeedPerPower);
    readFloat(L, "charge_sweet_spot_low", t.chargeSweetSpotLow);
    readFloat(L, "charge_sweet_spot_high", t.chargeSweetSpotHigh);
    readFloat(L, "charge_sweet_spot_bonus", t.chargeSweetSpotBonus);
    readTicks(L, "charge_full_ticks", t.chargeFullTicks);
    readTicks(L, "overcharge_grace_ticks", t.overchargeGraceTicks);
    readFloat(L, "overcharge_release_charge", t.overchargeReleaseCharge);

    readTicks(L, "one_timer_flight_window", t.oneTimerFlightWindow);
    readTicks(L, "one_timer_trap_window", t.oneTimerTrapWindow);
    readFloat(L, "one_timer_reach_height", t.oneTimerReachHeight);
    readFloat(L, "one_timer_flat_max_height", t.oneTimerFlatMaxHeight);
    readFloat(L, "one_timer_lofted_reach_scale", t.oneTimerLoftedReachScale);
    readFloat(L, "one_timer_volley_power_scale", t.oneTimerVolleyPowerScale);
    readFloat(L, "one_timer_scoop_power_scale", t.oneTimerScoopPowerScale);
    readTicks(L, "perfect_window_ticks", t.perfectWindowTicks);
    readTicks(L, "perfect_rearm_ticks", t.perfectRearmTicks);
    readTicks(L, "perfect_carry_decay_ticks", t.perfectCarryDecayTicks);
}

bool readBool(lua_State* L, const char* key, bool& out) {
    lua_getfield(L, -1, key);
    const bool ok = lua_isboolean(L, -1);
    if (ok) out = lua_toboolean(L, -1) != 0;
    lua_pop(L, 1);
    return ok;
}

void readCombat(lua_State* L, CombatTuning& t) {
    readTicks(L, "heavy_windup_ticks", t.heavyWindupTicks);
    readTicks(L, "heavy_active_ticks", t.heavyActiveTicks);
    readTicks(L, "heavy_recover_ticks", t.heavyRecoverTicks);
    readFloat(L, "heavy_speed", t.heavySpeed);
    readTicks(L, "heavy_lunge_ticks", t.heavyLungeTicks);
    readFloat(L, "heavy_reach", t.heavyReach);

    readTicks(L, "slide_windup_ticks", t.slideWindupTicks);
    readTicks(L, "slide_active_ticks", t.slideActiveTicks);
    readTicks(L, "slide_recover_ticks", t.slideRecoverTicks);
    readTicks(L, "slide_recover_hit_ticks", t.slideRecoverHitTicks);
    readTicks(L, "slide_travel_ticks", t.slideTravelTicks);
    readBool(L, "sprint_steal_enabled", t.sprintStealEnabled);
    readFloat(L, "sprint_steal_radius", t.sprintStealRadius);
    readFloat(L, "sprint_steal_min_speed", t.sprintStealMinSpeed);
    readFloat(L, "sprint_steal_front_dot", t.sprintStealFrontDot);
    readTicks(L, "sprint_steal_stagger_ticks", t.sprintStealStaggerTicks);
    readTicks(L, "sprint_steal_cooldown_ticks", t.sprintStealCooldownTicks);
    readFloat(L, "slide_speed", t.slideSpeed);
    readFloat(L, "slide_reach", t.slideReach);

    readTicks(L, "soft_stun_ticks", t.softStunTicks);
    readTicks(L, "knockdown_ticks", t.knockdownTicks);
    readTicks(L, "fence_slam_stun_ticks", t.fenceSlamStunTicks);
    readTicks(L, "get_up_ticks", t.getUpTicks);
    readTicks(L, "get_up_iframes", t.getUpIFrames);

    readFloat(L, "knockback_soft_speed", t.knockbackSoftSpeed);
    readFloat(L, "knockback_hard_speed", t.knockbackHardSpeed);
    readTicks(L, "knockback_ticks", t.knockbackTicks);
    readFloat(L, "fence_slam_speed_threshold", t.fenceSlamSpeedThreshold);

    readTicks(L, "hitstop_soft_ticks", t.hitstopSoftTicks);
    readTicks(L, "hitstop_hard_ticks", t.hitstopHardTicks);

    readFloat(L, "loose_ball_pop_speed", t.looseBallPopSpeed);
    readFloat(L, "loose_ball_pop_lift", t.looseBallPopLift);


    readBool(L, "award_item_on_off_ball_tackle", t.awardItemOnOffBallTackle);
    readBool(L, "award_item_when_ball_loose", t.awardItemWhenBallLoose);
}

void readRules(lua_State* L, RulesTuning& t) {
    readTicks(L, "item_spawn_cooldown_ticks", t.itemSpawnCooldownTicks);
    readInt(L, "max_held_items", t.maxHeldItems);
    readBool(L, "award_item_on_perfect_pass", t.awardItemOnPerfectPass);
    readTicks(L, "half_length_ticks", t.halfLengthTicks);
    readTicks(L, "kickoff_countdown_ticks", t.kickoffCountdownTicks);
    readTicks(L, "goal_celebration_ticks", t.goalCelebrationTicks);
    readTicks(L, "half_time_ticks", t.halfTimeTicks);
    readTicks(L, "match_intro_ticks", t.matchIntroTicks);
}

void readKeeper(lua_State* L, KeeperTuning& t) {
    readFloat(L, "base_save_chance", t.baseSaveChance);
    readFloat(L, "reach", t.reach);
    readFloat(L, "dive_reach", t.diveReach);
    readFloat(L, "corner_penalty", t.cornerPenalty);
    readFloat(L, "speed_reference", t.speedReference);
    readFloat(L, "speed_penalty", t.speedPenalty);
    readFloat(L, "charge_penalty", t.chargePenalty);
    readFloat(L, "one_timer_penalty", t.oneTimerPenalty);
    readFloat(L, "perfect_one_timer_penalty", t.perfectOneTimerPenalty);
    readFloat(L, "fatigue_per_save", t.fatiguePerSave);
    readTicks(L, "fatigue_window_ticks", t.fatigueWindowTicks);
    readFloat(L, "fatigue_floor", t.fatigueFloor);
    readFloat(L, "min_save_chance", t.minSaveChance);
    readFloat(L, "max_save_chance", t.maxSaveChance);
    readFloat(L, "arc_radius", t.arcRadius);
    readFloat(L, "ball_bias", t.ballBias);
    readFloat(L, "speed", t.speed);
    readFloat(L, "parry_speed", t.parrySpeed);
    readFloat(L, "parry_wide_bias", t.parryWideBias);
    readTicks(L, "dive_ticks", t.diveTicks);
    readTicks(L, "hold_ticks", t.holdTicks);
    readTicks(L, "distribute_cooldown", t.distributeCooldown);
    readFloat(L, "smother_radius", t.smotherRadius);
    readFloat(L, "smother_max_distance", t.smotherMaxDistance);
    readTicks(L, "smother_cooldown_ticks", t.smotherCooldownTicks);
    readFloat(L, "smother_lunge_speed", t.smotherLungeSpeed);
    readTicks(L, "smother_stun_ticks", t.smotherStunTicks);
    readFloat(L, "smother_knockback_speed", t.smotherKnockbackSpeed);
}

void readCamera(lua_State* L, CameraTuning& t) {
    readFloat(L, "pitch_degrees", t.pitchDegrees);
    readFloat(L, "fov_y", t.fovY);
    readFloat(L, "margin", t.margin);
    readFloat(L, "min_distance", t.minDistance);
    readFloat(L, "max_distance", t.maxDistance);
    readFloat(L, "position_smoothing", t.positionSmoothing);
    readFloat(L, "zoom_smoothing", t.zoomSmoothing);
    readFloat(L, "look_ahead", t.lookAhead);
    readFloat(L, "include_players_within", t.includePlayersWithin);
    readFloat(L, "target_clamp_x", t.targetClampX);
    readFloat(L, "target_clamp_z", t.targetClampZ);
}

void readSuper(lua_State* L, SuperTuning& t) {
    readTicks(L, "windup_ticks", t.windupTicks);
    readFloat(L, "world_slow_scale", t.worldSlowScale);
    readTicks(L, "meter_timeout_ticks", t.meterTimeoutTicks);
    readFloat(L, "cursor_speed", t.cursorSpeed);
    readFloat(L, "perfect_window", t.perfectWindow);
    readFloat(L, "good_window", t.goodWindow);
    readFloat(L, "ok_window", t.okWindow);
    readFloat(L, "perfect_save_scale", t.perfectSaveScale);
    readFloat(L, "save_scale_curve", t.saveScaleCurve);
    readFloat(L, "botched_save_chance", t.botchedSaveChance);
    readFloat(L, "shot_speed", t.shotSpeed);
    readTicks(L, "fail_stun_ticks", t.failStunTicks);
    readTicks(L, "team_cooldown_ticks", t.teamCooldownTicks);
}

// Counts, as integers. Everything else in the tables is a float or a tick count,
// so this is the one place that needs it.
void readInt(lua_State* L, const char* key, int& out) {
    lua_getfield(L, -1, key);
    if (lua_isnumber(L, -1)) out = static_cast<int>(lua_tointeger(L, -1));
    lua_pop(L, 1);
}

void readJuice(lua_State* L, JuiceTuning& t) {
    readFloat(L, "trauma_tackle", t.traumaTackle);
    readFloat(L, "trauma_knockdown", t.traumaKnockdown);
    readFloat(L, "trauma_fence_slam", t.traumaFenceSlam);
    readFloat(L, "trauma_goal", t.traumaGoal);
    readFloat(L, "trauma_save", t.traumaSave);
    readFloat(L, "trauma_decay_per_second", t.traumaDecayPerSecond);
    readFloat(L, "shake_max_offset", t.shakeMaxOffset);

    readFloat(L, "super_slow_mo_seconds", t.superSlowMoSeconds);
    readFloat(L, "super_slow_mo_scale", t.superSlowMoScale);
    readFloat(L, "perfect_shot_slow_mo_seconds", t.perfectShotSlowMoSeconds);
    readFloat(L, "perfect_shot_slow_mo_scale", t.perfectShotSlowMoScale);
    readFloat(L, "charged_shot_slow_mo_seconds", t.chargedShotSlowMoSeconds);
    readFloat(L, "charged_shot_slow_mo_scale", t.chargedShotSlowMoScale);
    readFloat(L, "goal_slow_mo_seconds", t.goalSlowMoSeconds);
    readFloat(L, "goal_slow_mo_scale", t.goalSlowMoScale);

    readFloat(L, "goal_flash_seconds", t.goalFlashSeconds);
    readFloat(L, "hitstop_flash_seconds", t.hitstopFlashSeconds);

    readInt(L, "dust_per_tackle", t.dustPerTackle);
    readInt(L, "sparks_per_fence_slam", t.sparksPerFenceSlam);
    readInt(L, "confetti_per_goal", t.confettiPerGoal);
    readInt(L, "dust_per_slide", t.dustPerSlide);
    readFloat(L, "particle_gravity", t.particleGravity);
    readFloat(L, "particle_drag_per_second", t.particleDragPerSecond);
    readFloat(L, "dust_life_seconds", t.dustLifeSeconds);
    readFloat(L, "spark_life_seconds", t.sparkLifeSeconds);
    readFloat(L, "confetti_life_seconds", t.confettiLifeSeconds);
    readInt(L, "max_particles", t.maxParticles);
}

void readDifficultyLevel(lua_State* L, AIDifficulty& t) {
    readFloat(L, "chase_nearest", t.chaseNearest);
    readFloat(L, "chase_second", t.chaseSecond);
    readFloat(L, "chase_other", t.chaseOther);
    readFloat(L, "press_nearest", t.pressNearest);
    readFloat(L, "press_second", t.pressSecond);
    readFloat(L, "press_other", t.pressOther);
    readBool(L, "allow_tackle", t.allowTackle);
    readBool(L, "allow_sprint_steal", t.allowSprintSteal);
    readFloat(L, "off_ball_foul_chance", t.offBallFoulChance);
    readTicks(L, "tackle_cooldown_ticks", t.tackleCooldownTicks);
    readTicks(L, "ball_action_cooldown_ticks", t.ballActionCooldownTicks);
    readFloat(L, "one_timer_chance", t.oneTimerChance);
    readFloat(L, "full_charge_chance", t.fullChargeChance);
    readFloat(L, "utility_noise", t.utilityNoise);
    readFloat(L, "aim_error", t.aimError);
    readTicks(L, "reaction_delay_ticks", t.reactionDelayTicks);
    readFloat(L, "keeper_smother_scale", t.keeperSmotherScale);
}

// Reads an ordered array of named levels, easiest first.
void readDifficulty(lua_State* L, DifficultyTuning& t) {
    lua_getfield(L, -1, "levels");
    if (!lua_istable(L, -1)) {
        lua_pop(L, 1);
        return;
    }

    DifficultyTuning staged;
    const auto count = static_cast<int>(lua_rawlen(L, -1));
    for (int i = 1; i <= count && staged.levelCount < DifficultyTuning::kMaxLevels; ++i) {
        lua_rawgeti(L, -1, i);
        if (lua_istable(L, -1)) {
            const int index = staged.levelCount;
            // Defaults first, so a level may specify only what it changes.
            staged.levels[index] = AIDifficulty{};

            lua_getfield(L, -1, "name");
            const char* name = lua_isstring(L, -1) ? lua_tostring(L, -1) : "level";
            std::snprintf(staged.names[index], DifficultyTuning::kNameLength, "%s", name);
            lua_pop(L, 1);

            readDifficultyLevel(L, staged.levels[index]);
            ++staged.levelCount;
        }
        lua_pop(L, 1);
    }
    lua_pop(L, 1);

    if (staged.levelCount > 0) t = staged;
}

std::int64_t fileWriteTime(const std::string& path) {
    std::error_code ec;
    const auto time = fs::last_write_time(path, ec);
    if (ec) return 0;
    return time.time_since_epoch().count();
}

}  // namespace

TuningStore::TuningStore() = default;
TuningStore::~TuningStore() = default;

bool TuningStore::loadFile(const std::string& path) {
    // A fresh interpreter per file, with no libraries opened. Tuning files are
    // data, not programs: they cannot read the filesystem, spawn processes or
    // reach the engine. The mod sandbox in Phase 6 is a much larger version of
    // this same idea (DESIGN.md 6.6).
    lua_State* L = luaL_newstate();
    if (!L) {
        lastError_ = "failed to create Lua state";
        return false;
    }

    struct StateGuard {
        lua_State* state;
        ~StateGuard() { lua_close(state); }
    } guard{L};

    if (luaL_loadfile(L, path.c_str()) != LUA_OK) {
        lastError_ = lua_tostring(L, -1) ? lua_tostring(L, -1) : "load failed";
        return false;
    }
    if (lua_pcall(L, 0, 1, 0) != LUA_OK) {
        lastError_ = lua_tostring(L, -1) ? lua_tostring(L, -1) : "execution failed";
        return false;
    }
    if (!lua_istable(L, -1)) {
        lastError_ = path + ": expected the file to return a table";
        return false;
    }

    // Parse into a copy, then commit. A file that is half-valid must not leave
    // the live tables half-updated mid-session.
    TuningTables staged = tables_;

    const std::string filename = fs::path(path).filename().string();
    if (filename == "movement.lua") {
        readMovement(L, staged.movement);
    } else if (filename == "ball.lua") {
        readBall(L, staged.ball);
    } else if (filename == "combat.lua") {
        readCombat(L, staged.combat);
    } else if (filename == "rules.lua") {
        readRules(L, staged.rules);
    } else if (filename == "keeper.lua") {
        readKeeper(L, staged.keeper);
    } else if (filename == "camera.lua") {
        readCamera(L, staged.camera);
    } else if (filename == "super.lua") {
        readSuper(L, staged.super);
    } else if (filename == "juice.lua") {
        readJuice(L, staged.juice);
    } else if (filename == "difficulty.lua") {
        readDifficulty(L, staged.difficulty);
    } else {
        lastError_ = path + ": no parser registered for this tuning file";
        return false;
    }

    tables_ = staged;
    return true;
}

std::string resolveTuningDirectory(const std::string& compiledPath,
                                   const std::string& executableDir) {
    // A tuning directory is one with tables in it. A stray empty `tuning/` must not
    // shadow the real one, which is why this asks for content rather than a name.
    return resolveDataDirectory(compiledPath, executableDir, "tuning",
                                [](const fs::path& candidate) {
                                    return directoryHoldsFile(candidate, ".lua");
                                });
}

bool TuningStore::loadAll(const std::string& directory) {
    directory_ = directory;
    watched_.clear();
    lastError_.clear();

    std::error_code ec;
    if (!fs::is_directory(directory, ec)) {
        lastError_ = "tuning directory not found: " + directory;
        logWarn("{} — using built-in defaults", lastError_);
        return false;
    }

    bool allOk = true;
    // Sorted so load order does not depend on directory iteration order.
    std::vector<std::string> paths;
    for (const auto& entry : fs::directory_iterator(directory, ec)) {
        if (entry.is_regular_file() && entry.path().extension() == ".lua") {
            paths.push_back(entry.path().string());
        }
    }
    std::sort(paths.begin(), paths.end());

    for (const std::string& path : paths) {
        if (loadFile(path)) {
            watched_.push_back(WatchedFile{path, fileWriteTime(path)});
        } else {
            logError("tuning: {}", lastError_);
            allOk = false;
        }
    }

    if (allOk) ++reloadCount_;
    logInfo("tuning: loaded {} file(s) from {}", watched_.size(), directory);

    // Every other table has defaults close to the shipped values, so a missing
    // file is nearly invisible. Difficulty has no meaningful default — with no
    // levels the AI silently falls back to built-in behaviour and the HUD can
    // only say "default" — so say so plainly instead.
    if (tables_.difficulty.levelCount == 0) {
        logWarn("tuning: no AI difficulty levels loaded — expected {}/difficulty.lua; "
                "the AI will use built-in defaults and difficulty cycling will do nothing",
                directory);
    }
    return allOk;
}

bool TuningStore::pollForChanges() {
    bool reloaded = false;

    for (WatchedFile& file : watched_) {
        const std::int64_t now = fileWriteTime(file.path);
        if (now == file.lastWriteTime || now == 0) continue;

        file.lastWriteTime = now;
        if (loadFile(file.path)) {
            logInfo("tuning: reloaded {}", fs::path(file.path).filename().string());
            reloaded = true;
        } else {
            // Editors save partial files; a parse failure keeps the previous
            // values so a stray keystroke never breaks the running session.
            logWarn("tuning: {} (keeping previous values)", lastError_);
        }
    }

    if (reloaded) {
        ++reloadCount_;
        for (const auto& callback : callbacks_) callback();
    }
    return reloaded;
}

std::vector<std::pair<std::string, std::uint64_t>> TuningStore::tableHashes() const {
    // Named for the file each table is loaded from, since the name is there to be
    // read by somebody deciding what to re-download.
    const auto one = [](const char* name, const void* bytes, std::size_t size) {
        StateHasher h;
        h.bytes(bytes, size);
        return std::make_pair(std::string(name), h.digest());
    };
    return {
        one("movement.lua", &tables_.movement, sizeof(tables_.movement)),
        one("juice.lua", &tables_.juice, sizeof(tables_.juice)),
        one("ball.lua", &tables_.ball, sizeof(tables_.ball)),
        one("combat.lua", &tables_.combat, sizeof(tables_.combat)),
        one("rules.lua", &tables_.rules, sizeof(tables_.rules)),
        one("keeper.lua", &tables_.keeper, sizeof(tables_.keeper)),
        one("camera.lua", &tables_.camera, sizeof(tables_.camera)),
        one("super.lua", &tables_.super, sizeof(tables_.super)),
        one("difficulty.lua", &tables_.difficulty, sizeof(tables_.difficulty)),
    };
}

std::uint64_t TuningStore::contentHash() const {
    // Built from the itemised list rather than beside it, so a table added to one
    // and forgotten in the other cannot leave the handshake comparing a hash that
    // covers it against a diff that does not.
    StateHasher h;
    for (const auto& [name, hash] : tableHashes()) {
        h.bytes(name.data(), name.size());
        h.value(hash);
    }
    return h.digest();
}

}  // namespace fb
