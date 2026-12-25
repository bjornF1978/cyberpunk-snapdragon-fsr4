// npu-fsr4 effects: what is asked of the game itself, on its own thread: loading screens, weather, the player's place, roofs and ground.
#pragma once

namespace {

uint64_t sceneProbeTotal() {
    if (!g_host) return 0;
    for (size_t i = 0; i < kEffectCount; ++i) {
        if (g_rem[i] > 0) {
            rg_remove_stats st{};
            g_host->node_remove_stats(g_rem[i], &st);
            return st.ran + st.removed;
        }
    }
    return 0;
}

void updateStagger() {
    if (!g_host) return;

    const uint64_t tot = sceneProbeTotal();
    if (tot == g_lastSceneTot) {
        if (++g_staleTicks >= kGapTicks && !g_inGap) {
            g_inGap = true;
            g_staggerLive.store(false, std::memory_order_release);
            restoreAllNodes();
        }
        return;
    }
    g_lastSceneTot = tot;
    g_staleTicks = 0;
    advanceTsRing();

    if (g_inGap) {
        g_inGap = false;
        g_warmup = kWarmupFrames;
    }
    if (const uint32_t hold = g_holdReq.exchange(0, std::memory_order_acq_rel)) {   // a camera cut
        if (g_holdLeft < hold) g_holdLeft = hold;
    }
    if (g_warmup > 0) {
        --g_warmup;
        ++g_fullFrames;
        g_staggerLive.store(false, std::memory_order_release);
        restoreAllNodes();
        return;
    }

    ++g_frameTick;
    g_tickNow.store(g_frameTick, std::memory_order_release);
    g_staggerLive.store(true, std::memory_order_release);
    const bool holding = g_holdLeft > 0;
    if (holding) { --g_holdLeft; ++g_fullFrames; }
    g_holding.store(holding, std::memory_order_release);
    const bool odd = (g_frameTick & 1ULL) != 0;
    const uint32_t act = g_activeMask.load(std::memory_order_acquire);
    const uint32_t oddMask = g_oddMask.load(std::memory_order_acquire);

    for (size_t i = 0; i < kEffectCount; ++i) {
        if (g_rem[i] <= 0) continue;
        const bool en = (act & (1u << i)) != 0;
        const bool runsOdd = (oddMask & (1u << i)) != 0;
        const bool wantSkip = en && !holding && (runsOdd ? !odd : odd);
        setRemove(i, wantSkip);
    }
}

// what the game's scripts know, on the game thread five times a second: the rain (WeatherSystem) and where the
// player - or the car the player drives - stands. A function that is missing or answers something else is left alone.
// is there a world to ask about? With none (a save is loading, a session was left, the game is closing) the game's own script
// functions read through an empty pointer, and the game writes a crash report and stops before any __except of ours,
// each time in GetWeatherSystem. This is the very pointer it reads.
bool worldThere(const RED4ext::GameInstance* game) {
    constexpr size_t kWorldAt = 0x78;
    return game && *reinterpret_cast<void* const*>(reinterpret_cast<const uint8_t*>(game) + kWorldAt) != nullptr;
}
bool callFloat(void* self, RED4ext::CBaseFunction* fn, float* out) {
    if (!self || !fn || !fn->returnType || !fn->returnType->type || fn->params.Size() != 0) return false;
    if (fn->returnType->type->GetName() != RED4ext::CName("Float")) return false;
    float v = 0;
    RED4ext::StackArgs_t args;
    if (!RED4ext::ExecuteFunction(self, fn, &v, args) || !(v >= -1000000.0f && v <= 1000000.0f)) return false;
    *out = v;
    return true;
}
// does the game itself call the place where this one stands inside? For the log, and to trust the rain map sooner (askCeilings).
void askInside(RED4ext::Handle<RED4ext::IScriptable>* who) {
    static RED4ext::CBaseFunction* fn = nullptr;
    static bool looked = false;
    if (!looked) {
        looked = true;
        auto* rtti = RED4ext::CRTTISystem::Get();
        fn = rtti ? rtti->GetFunction("IsEntityInInteriorArea") : nullptr;
        if (fn && !(fn->returnType && fn->returnType->type && fn->returnType->type->GetName() == RED4ext::CName("Bool") && fn->params.Size() == 1
            && fn->params[0] && fn->params[0]->type && fn->params[0]->type->GetSize() == sizeof *who)) fn = nullptr;
        logInfo(fn ? "The game can be asked whether the player is inside." : "The game cannot be asked whether the player is inside.");
    }
    if (!fn) return;
    bool yes = false;
    RED4ext::StackArgs_t args;
    args.emplace_back(nullptr, who);
    if (RED4ext::ExecuteFunction(static_cast<void*>(who->instance), fn, &yes, args)) g_gameInside.store(yes ? 1 : 0, std::memory_order_relaxed);
}
bool askInsideSafely(RED4ext::Handle<RED4ext::IScriptable>* who) {
    __try {
        askInside(who);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

void askWeather() {
    static bool looked = false, told = false;
    static RED4ext::CClass *weather = nullptr, *players = nullptr;
    static RED4ext::CBaseFunction *fnRain = nullptr, *fnMoist = nullptr, *fnPools = nullptr, *fnPlayer = nullptr, *fnPlace = nullptr;
    auto* engine = RED4ext::CGameEngine::Get();
    if (!engine || !engine->framework || !worldThere(engine->framework->gameInstance)) return;
    if (!looked) {
        looked = true;
        auto* rtti = RED4ext::CRTTISystem::Get();
        if (!rtti) return;
        weather = rtti->GetClass("worldWeatherScriptInterface");
        players = rtti->GetClass("cpPlayerSystem");
        auto* entity = rtti->GetClass("entEntity");
        if (weather) {
            fnRain = weather->GetFunction("GetRainIntensity");
            fnMoist = weather->GetFunction("GetRainMoisture");
            fnPools = weather->GetFunction("GetRainPuddles");
        }
        if (players) fnPlayer = players->GetFunction("GetLocalPlayerControlledGameObject");
        if (entity) fnPlace = entity->GetFunction("GetWorldPosition");
        char buf[240];
        std::snprintf(buf, sizeof buf, "The game's scripts: weather %s (rain %s, moisture %s, puddles %s), player %s, place %s.",
            weather ? "yes" : "no", fnRain ? "yes" : "no",
                      fnMoist ? "yes" : "no", fnPools ? "yes" : "no", fnPlayer ? "yes" : "no", fnPlace ? "yes" : "no");
        logInfo(buf);
    }
    auto* game = engine->framework->gameInstance;
    bool player = false;
    if (players && fnPlayer && fnPlace && fnPlace->returnType && fnPlace->returnType->type
        && fnPlace->returnType->type->GetSize() == sizeof(RED4ext::Vector4)) {
        RED4ext::Handle<RED4ext::IScriptable> who;
        RED4ext::StackArgs_t none, none2;
        auto* system = game->GetSystem(players);
        if (system && RED4ext::ExecuteFunction(system, fnPlayer, &who, none) && who) {
            RED4ext::Vector4 at{};
            if (RED4ext::ExecuteFunction(who.instance, fnPlace, &at, none2) && std::abs(at.Z) < 5000 && (at.X != 0 || at.Y != 0)) {
                player = true;
                g_feet.store(at.Z, std::memory_order_relaxed);
                g_playerX.store(at.X, std::memory_order_relaxed);
                g_playerY.store(at.Y, std::memory_order_relaxed);
                g_feetTick.store(GetTickCount64(), std::memory_order_release);
            }
            static bool stopped = false;
            if (player && !stopped && !askInsideSafely(&who)) {
                stopped = true;
                g_gameInside.store(-1, std::memory_order_relaxed);
                logWarn("Asking the game whether the player is inside failed; never asked again.");
            }
        }
    }
    if (!player) return;                                 // nobody in the world yet, or no longer: the weather can wait
    RED4ext::Handle<RED4ext::IScriptable> kept;          // let go of at once: it was kept from one world to the next
    void* sky = weather ? static_cast<void*>(game->GetSystem(weather)) : nullptr;
    if (weather && !sky && fnRain) {                     // not a system by that name: the script's own way to it
        static auto* fnGet = [] {
            auto* rtti = RED4ext::CRTTISystem::Get();
            auto* gi = rtti ? rtti->GetClass("ScriptGameInstance") : nullptr;
            return gi ? static_cast<RED4ext::CBaseFunction*>(gi->GetFunction("GetWeatherSystem")) : nullptr;
        }();
        if (fnGet) {
            RED4ext::ScriptGameInstance self;
            RED4ext::StackArgs_t args;
            args.emplace_back(nullptr, &self);
            if (RED4ext::ExecuteFunction(static_cast<void*>(players ? game->GetSystem(players) : nullptr), fnGet, &kept, args) && kept) sky = kept.instance;
        }
    }
    float v = 0;
    uint32_t known = 0;
    if (callFloat(sky, fnRain, &v)) { g_rainNow.store(v); known |= 1; }
    if (callFloat(sky, fnMoist, &v)) { g_rainMoist.store(v); known |= 2; }
    if (callFloat(sky, fnPools, &v)) { g_rainPools.store(v); known |= 4; }
    g_rainKnown.store(known);
    if (!told) {
        told = true;
        char buf[160];
        std::snprintf(buf, sizeof buf, "The weather %s, values known: %u (7 = all three).", sky ? "answers" : "was not found", known);
        logInfo(buf);
    }
}

void askCeilings() {
    static RED4ext::CClass* spatial = nullptr;
    static RED4ext::CBaseFunction* ray = nullptr;
    uint32_t* map = g_ceil.map.load(std::memory_order_acquire);
    if (!map || g_ceil.state.load() == 2 || GetTickCount64() - g_feetTick.load() > 1000) return;
    auto* engine = RED4ext::CGameEngine::Get();
    if (!engine || !engine->framework || !worldThere(engine->framework->gameInstance)) return;
    if (!ray) {
        auto* rtti = RED4ext::CRTTISystem::Get();
        for (const char* name : {"gameSpatialQueriesSystem", "gameISpatialQueriesSystem"}) {
            auto* c = rtti ? rtti->GetClass(name) : nullptr;
            if (!c) continue;
            if (!spatial && engine->framework->gameInstance->GetSystem(c)) spatial = c;
            if (!ray) ray = c->GetFunction("SyncRaycastByCollisionGroup");
        }
        std::string is = "Ceilings: ";
        bool fits = spatial && ray && ray->returnType && ray->returnType->type
            && ray->returnType->type->GetName() == RED4ext::CName("Bool") && ray->params.Size() >= 4 && ray->params.Size() <= 6;
        static constexpr uint32_t want[] = {16, 16, 8, sizeof(RED4ext::physics::TraceResult), 1, 1};   // the types' sizes
        if (ray) for (uint32_t i = 0; i < ray->params.Size(); ++i) {
            const auto name = ray->params[i] && ray->params[i]->type ? ray->params[i]->type->GetName() : RED4ext::CName();
            const char* s = name.ToString();
            is += s ? s : "?";
            is += ' ';
            fits = fits && i < 6 && ray->params[i] && ray->params[i]->type && ray->params[i]->type->GetSize() == want[i];
        }
        is += fits ? "- as expected." : spatial ? "- not as expected: never asked." : "the system is not there: never asked.";
        logInfo(is.c_str());
        g_ceil.state.store(fits ? 1u : 2u);
        if (!fits) return;
        for (int y = -kCeilRadius; y <= kCeilRadius; ++y)
            for (int x = -kCeilRadius; x <= kCeilRadius; ++x)
                if (x * x + y * y <= kCeilRadius * kCeilRadius) g_ceil.order.emplace_back(x, y);
        std::sort(g_ceil.order.begin(), g_ceil.order.end(), [](const auto& a,
            const auto& b) { return a.first * a.first + a.second * a.second < b.first * b.first + b.second * b.second; });
    }
    const float px = g_playerX.load(), py = g_playerY.load(), body = g_feet.load();
    if (std::abs(px) < 1 && std::abs(py) < 1) return;    // the start menu's own little world
    const uint64_t now = GetTickCount64();
    auto* system = engine->framework->gameInstance->GetSystem(spatial);
    if (!system) return;
    LARGE_INTEGER f, t0, t1;
    QueryPerformanceFrequency(&f);
    QueryPerformanceCounter(&t0);
    alignas(16) static RED4ext::physics::TraceResult hit{};
    // 1 something in the way, 0 free, -1 no answer
    const auto cast = [&](float x0, float y0, float z0, float x1, float y1, float z1) -> int {
        RED4ext::Vector4 from{}, to{};
        from.X = x0;
        from.Y = y0;
        from.Z = z0;
        to.X = x1;
        to.Y = y1;
        to.Z = z1;
        from.W = to.W = 1;
        RED4ext::CName group("Static");
        bool yes = true, no = false, found = false;
        RED4ext::StackArgs_t args;
        args.emplace_back(nullptr, &from);
        args.emplace_back(nullptr, &to);
        args.emplace_back(nullptr, &group);
        args.emplace_back(nullptr, &hit);
        if (ray->params.Size() > 4) args.emplace_back(nullptr, &yes);     // only what stands still
        if (ray->params.Size() > 5) args.emplace_back(nullptr, &no);
        if (!RED4ext::ExecuteFunction(system, ray, &found, args)) return -1;
        g_ceil.rays.fetch_add(1);
        return found ? 1 : 0;
    };
    // the ground under the player, five times a second
    static GroundUnder under;
    static uint64_t probed = 0;
    if (now - probed >= 200) {
        probed = now;
        const int down = cast(px, py, body + 1.0f, px, py, body - kUnderFeet);
        if (down >= 0) {
            g_ground.store(groundUnder(under, body, down == 1, hit.position.Z, now), std::memory_order_relaxed);
            g_groundTick.store(now, std::memory_order_release);
        }
    }
    const float feet = groundLevel();
    const int cx = static_cast<int>(std::floor(px)), cy = static_cast<int>(std::floor(py));
    float fx = g_lookX.load(std::memory_order_relaxed), fy = g_lookY.load(std::memory_order_relaxed);
    const float fl = std::sqrt(fx * fx + fy * fy);
    if (fl > 0.05f) { fx /= fl; fy /= fl; } else { fx = g_ceil.fx; fy = g_ceil.fy; }
    const bool allDone = g_ceil.phase == 1 && g_ceil.next >= g_ceil.order.size();
    if (cx != g_ceil.cx || cy != g_ceil.cy || std::abs(feet - g_ceil.feet) > 1 || fx * g_ceil.fx + fy * g_ceil.fy < 0.8f || (allDone
        && now - g_ceil.begun > 2000)) {
        g_ceil.cx = cx;
        g_ceil.cy = cy;
        g_ceil.feet = feet;
        g_ceil.fx = fx;
        g_ceil.fy = fy;
        g_ceil.next = 0;
        g_ceil.phase = 0;
        g_ceil.begun = now;
    } else if (allDone) { g_ceil.frames.fetch_add(1); return; }
    const auto wayOut = [&](float x, float y, int k, float from) {     // 60 m at 45 degrees up
        const float a = 0.7853982f * k + 0.2f, z = from + 2.3f;
        return cast(x, y, z, x + 42.4f * std::cos(a), y + 42.4f * std::sin(a), z + 42.4f);
    };
    if (now - g_ceil.looked > 4000) {                      // for the log: what is above the player
        g_ceil.looked = now;
        uint32_t ways = 0;
        for (int k = 0; k < 8; ++k) ways |= wayOut(px, py, k, feet) == 0 ? 1u << k : 0u;
        const int up = cast(px, py, feet + 2.3f, px, py, feet + 250.0f);
        const float h = up == 1 ? std::clamp(hit.position.Z - feet, 0.0f, 254.0f) : 255.0f;
        g_ceil.here.store(ways | static_cast<uint32_t>(h) << 8);
        const int down = cast(px, py, body + 1.0f, px, py, body - kUnderFeet);     // can the ground be trusted?
        if (down != 1) ++g_ceil.wrongGround;                 // one who flies (the benchmark) says nothing of the rays
        else if (std::abs(hit.position.Z - body) < 0.5f) ++g_ceil.rightGround;
    }
    // what lies ahead first; from 12 m away one answer for 2 x 2 m (a third of the rays); and for each place its own
    // ground, by a ray down, so that water lies on the street also when the player stands on a stair above it, and what was
    // asked up there still holds down here.
    constexpr float kDown = 9;
    float* const heights = reinterpret_cast<float*>(map + kCeilSize * kCeilSize);
    const bool trust = g_ceil.rightGround >= g_ceil.wrongGround;
    // some ceilings no ray meets (a flat high up in a hotel). The game's rain map shows the building going on above them, so where
    // the map has something high up and a ray straight up meets nothing at all, that place is inside.
    const int lookAt = g_roofLookAt.load(std::memory_order_acquire);
    const RoofLook* const roofs = lookAt < 0 ? nullptr : &g_roofLook[lookAt];
    const float least = g_gameInside.load(std::memory_order_relaxed) == 1 ? 14.0f : 25.0f;     // trees and signs are lower
    constexpr float kStraightUp = 250.0f;
    static uint64_t mapLate = 0;                         // since when the map does not reach the places close by
    const int64_t mostTime = g_ceil.phase == 0 ? 220 : 150;
    const auto place = [](int x, int y) { return static_cast<size_t>(y & (kCeilSize - 1)) * kCeilSize + static_cast<size_t>(x & (kCeilSize - 1)); };
    const auto tagOf = [](int x, int y) { return ((static_cast<uint32_t>(x) & 0x7fffu) | (static_cast<uint32_t>(y) & 0x7fffu) << 15) << 2; };
    const auto known = [&](int x, int y, bool fine) {      // cast again on another floor, and now and then: the city loads in as one comes nearer
        const size_t at = place(x, y);
        if ((g_ceil.tag[at] & ~3u) != tagOf(x, y) || !(g_ceil.tag[at] & 3u) || (fine && (g_ceil.how[at] & 1u))
            || now - g_ceil.tick[at] >= (fine ? 45000u : 20000u)) return false;
        float top;
        if ((g_ceil.how[at] & 4u) && roofs && roofs->at(static_cast<float>(x) + 0.5f, static_cast<float>(y) + 0.5f, &top)) return false;
        if (!(g_ceil.how[at] & 2u)) return std::abs(g_ceil.level[at] - feet) < 2.5f;
        return feet < g_ceil.level[at] + 1.5f && g_ceil.height[at] < feet + 2.3f && g_ceil.height[at] > feet - kDown;
    };
    for (int cells = 0; cells < 64; ) {
        if (g_ceil.next >= g_ceil.order.size()) {
            if (g_ceil.phase == 1) break;
            g_ceil.phase = 1;
            g_ceil.next = 0;
            g_ceil.ahead.fetch_add(1);
        }
        const auto [dx, dy] = g_ceil.order[g_ceil.next++];
        const int far2 = dx * dx + dy * dy;
        const bool ahead = far2 < 36 || static_cast<float>(dx) * g_ceil.fx + static_cast<float>(dy) * g_ceil.fy > 0.5f * std::sqrt(static_cast<float>(far2));
        if (ahead != (g_ceil.phase == 0)) continue;
        const bool wide = far2 > 144;
        const int x = cx + dx, y = cy + dy;
        if ((wide && ((x | y) & 1)) || known(x, y, !wide)) continue;
        const float mx = static_cast<float>(x) + (wide ? 1.0f : 0.5f), my = static_cast<float>(y) + (wide ? 1.0f : 0.5f);
        float ground = feet;
        bool found = false, failed = false, grounded = false, hidden = false, unsure = false;
        float top;
        if (far2 < 400) {                                // just loaded in: the map is there within a second
            if (roofs && roofs->at(mx, my, &top)) mapLate = 0;
            else {
                if (!mapLate) mapLate = now;
                if (now - mapLate < 1500) { --g_ceil.next; break; }
            }
        }
        if (trust) {
            const int down = cast(mx, my, feet + 2.3f, mx, my, feet - kDown);
            failed = down < 0;
            grounded = down == 1;
            if (grounded) ground = hit.position.Z;
            else if (!failed) {                          // the ground there may be higher than where the ray began: up a stair, a square above the street
                const int again = cast(mx, my, feet + 7.0f, mx, my, feet + 2.2f);
                failed = again < 0;
                grounded = again == 1;
                if (grounded) { ground = hit.position.Z; g_ceil.higher.fetch_add(1); }
            }
            (grounded ? g_ceil.ground : g_ceil.noGround).fetch_add(1);
        }
        if (!failed) {
            const int up = cast(mx, my, ground + 2.3f, mx, my, ground + 14.0f);     // from above people and cars
            found = up == 1;
            failed = up < 0;
        }
        if (!found && !failed) {                         // nothing close above: outside, or a high hall or shaft?
            auto& sky = g_ceil.sky[wide ? 1 : 0];
            const int shift = wide ? 2 : 1, bx = x >> shift, by = y >> shift, half = kCeilSize / 2;
            const size_t b = static_cast<size_t>(by & (half - 1)) * half + static_cast<size_t>(bx & (half - 1));
            const uint32_t tag = tagOf(bx, by);
            if ((sky.tag[b] & ~3u) != tag || !(sky.tag[b] & 3u) || std::abs(sky.level[b] - ground) >= 2.5f || now - sky.tick[b] >= 20000) {
                uint32_t free = 0;
                int n = 0;
                for (int turn = 0; turn < 2 && n < 2 && !failed; ++turn)     // first the ways that were free next to it
                    for (int k = 0; k < 8 && n < 2 && !failed; ++k) {
                        if (((g_ceil.goodWays >> k) & 1u) != (turn == 0 ? 1u : 0u)) continue;
                        const int w = wayOut(mx, my, k, ground);
                        failed = w < 0;
                        if (w == 0) { free |= 1u << k; ++n; }
                    }
                if (n >= 2) g_ceil.goodWays = free;
                sky.tag[b] = tag | (n >= 2 ? 1u : 2u);
                sky.level[b] = ground;
                sky.tick[b] = now;
            }
            if ((sky.tag[b] & 3u) == 2u) { found = true; g_ceil.shut.fetch_add(1); }
        }
        if (!found && !failed) {                         // open to the rays: what does the rain map say?
            const Above above = roofs ? whatIsAbove(*roofs, mx, my, ground, least, kStraightUp - 10) : Above::notKnown;
            unsure = above == Above::notKnown;
            if (above == Above::high) {
                const int up = cast(mx, my, ground + 2.3f, mx, my, ground + kStraightUp);
                failed = up < 0;
                hidden = up == 0;
                if (hidden) { found = true; g_ceil.unseen.fetch_add(1); }
            }
        }
        if (failed) {
            g_ceil.state.store(2);
            logWarn("Ceilings: the game did not answer; never asked again.");
            return;
        }
        for (int k = 0; k < (wide ? 4 : 1); ++k) {
            const int X = x + (k & 1), Y = y + (k >> 1);
            if (k && known(X, Y, true)) continue;        // it has a closer answer
            const size_t at = place(X, Y);
            // no ground this time, from another height: what was found before is still true
            if (trust && !grounded && (g_ceil.tag[at] & ~3u) == tagOf(X, Y) && (g_ceil.tag[at] & 3u) && (g_ceil.how[at] & 2u)
                && std::abs(g_ceil.height[at] - feet) < kDown) {
                g_ceil.fell.fetch_add(1);
                g_ceil.level[at] = feet;
                g_ceil.tick[at] = now;
                continue;
            }
            const bool old = (g_ceil.tag[at] & ~3u) == tagOf(X, Y) && (g_ceil.tag[at] & 3u);
            if (!believe(g_ceil.second[at], old, g_ceil.height[at], (g_ceil.tag[at] & 3u) >= 2u, ground, found)) {
                g_ceil.doubted.fetch_add(1);
                continue;                                // its time stays old, or its height another: asked again on the next round
            }
            const uint32_t tag = tagOf(X, Y) | (hidden ? 3u : found ? 2u : 1u);
            if ((g_ceil.tag[at] & ~3u) == (tag & ~3u) && (g_ceil.tag[at] & 3u)) {
                if (g_ceil.tag[at] != tag) g_ceil.turned.fetch_add(1);
                if (std::abs(g_ceil.height[at] - ground) > 0.4f) g_ceil.moved.fetch_add(1);
            }
            if ((g_ceil.tag[at] & ~3u) != (tag & ~3u) || std::abs(g_ceil.height[at] - ground) > 0.05f) {
                map[at] = 0;                             // the shaders may be reading: not known while the height changes
                std::atomic_thread_fence(std::memory_order_release);
                heights[at] = ground;
                std::atomic_thread_fence(std::memory_order_release);
                map[at] = tag;
                g_ceil.height[at] = ground;
            } else if (g_ceil.tag[at] != tag) map[at] = tag;
            g_ceil.tag[at] = tag;
            g_ceil.level[at] = feet;
            g_ceil.tick[at] = now;
            g_ceil.how[at] = static_cast<uint8_t>((wide ? 1u : 0u) | (grounded ? 2u : 0u) | (unsure ? 4u : 0u));
        }
        (found ? g_ceil.covered : g_ceil.open).fetch_add(1);
        ++cells;
        QueryPerformanceCounter(&t1);
        if ((t1.QuadPart - t0.QuadPart) * 1000000 / f.QuadPart >= mostTime) break;
    }
    QueryPerformanceCounter(&t1);
    g_ceil.microseconds.fetch_add(static_cast<uint32_t>((t1.QuadPart - t0.QuadPart) * 1000000 / f.QuadPart));
    g_ceil.frames.fetch_add(1);
}
bool askCeilingsSafely() {
    __try {
        askCeilings();
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

// where the camera looks, once a tick: a few microseconds.
using effects::GameTick;
constexpr size_t kTicks = 16;
std::mutex g_tickMtx;
std::array<GameTick, kTicks> g_ticks{};                  // a ring; number is counted from 1
uint32_t g_tickCount = 0;

void askCamera() {
    static bool looked = false;
    static RED4ext::CClass* cameras = nullptr;
    static RED4ext::CBaseFunction* fnForward = nullptr;
    LARGE_INTEGER now{};
    QueryPerformanceCounter(&now);
    auto* engine = RED4ext::CGameEngine::Get();
    if (!engine || !engine->framework || !worldThere(engine->framework->gameInstance)) return;
    if (!looked) {
        looked = true;
        auto* rtti = RED4ext::CRTTISystem::Get();
        cameras = rtti ? rtti->GetClass("gameCameraSystem") : nullptr;
        if (cameras) fnForward = cameras->GetFunction("GetActiveCameraForward");
        if (fnForward && (!fnForward->returnType || !fnForward->returnType->type || fnForward->params.Size() != 0 ||
                          fnForward->returnType->type->GetSize() != sizeof(RED4ext::Vector4))) fnForward = nullptr;
    }
    auto* system = cameras && fnForward ? engine->framework->gameInstance->GetSystem(cameras) : nullptr;
    if (!system && fnForward) {                          // it may be known by its interface only
        static auto* general = RED4ext::CRTTISystem::Get()->GetClass("gameICameraSystem");
        if (general) system = engine->framework->gameInstance->GetSystem(general);
    }
    RED4ext::Vector4 way{};
    RED4ext::StackArgs_t none;
    const bool ok = system && RED4ext::ExecuteFunction(system, fnForward, &way, none) && std::abs(way.X * way.X + way.Y * way.Y + way.Z * way.Z - 1.0f) < 0.02f;
    static int told = 0;                                 // the first ticks may come before there is a camera
    if ((ok && told < 2) || (!ok && told == 0 && g_tickNow.load(std::memory_order_relaxed) > 300)) {
        told = ok ? 2 : 1;
        char buf[160];
        std::snprintf(buf, sizeof buf, "The game's camera %s (class %s, function %s, system %s).", ok ? "answers" : "does not answer", cameras ? "yes" : "no",
                      fnForward ? "yes" : "no", system ? "yes" : "no");
        logInfo(buf);
    }
    if (!ok) return;
    std::lock_guard<std::mutex> lock(g_tickMtx);
    g_ticks[g_tickCount % kTicks] = {now.QuadPart, {way.X, way.Y, way.Z}, g_tickCount + 1};
    ++g_tickCount;
}
bool askCameraSafely() {
    __try {
        askCamera();
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

// An access of ours that fails turns the asking off for good. One that fails inside the game stops the game all the same (worldThere).
bool askWeatherSafely() {
    __try {
        askWeather();
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool onUpdate(RED4ext::CGameApplication*) {
    if (!g_loaded.load(std::memory_order_acquire)) return false;

    if (g_qpcFreq > 0) {
        LARGE_INTEGER nowQpc{};
        QueryPerformanceCounter(&nowQpc);
        if (g_prevQpc != 0 && !g_inGap && g_warmup == 0 && g_holdLeft == 0) {
            const double dtFrameMs = static_cast<double>(nowQpc.QuadPart - g_prevQpc) * 1000.0 /
                                     static_cast<double>(g_qpcFreq);
            if (dtFrameMs >= 2.0 && dtFrameMs <= 150.0) {
                if ((g_frameTick & 1ULL) == 0) {
                    g_evenSum += dtFrameMs;
                    ++g_evenCnt;
                } else {
                    g_oddSum += dtFrameMs;
                    ++g_oddCnt;
                }
            }
        }
        g_prevQpc = nowQpc.QuadPart;
    }

    const uint64_t now = GetTickCount64();
    if (now - g_lastIniPoll >= kIniPollMs) {
        g_lastIniPoll = now;
        pollSettingsIni(false);
    }

    updateStagger();

    static bool cameraStopped = false;
    if (!cameraStopped && !g_inGap && !askCameraSafely()) {
        cameraStopped = true;
        logWarn("Asking the game for its camera failed; never asked again. Only the delay line in npu-fsr4's log misses it.");
    }

    static uint64_t askedAt = 0;
    if (now - askedAt >= 200 && !g_inGap && g_warmup == 0 && roofWanted()) {
        askedAt = now;
        static bool stopped = false;
        if (!stopped && !askWeatherSafely()) {
            stopped = true;
            logWarn("Asking the game's scripts failed; no more tries. Puddles outside stay off.");
        }
    }

    if (!g_inGap && g_warmup == 0 && g_ceil.state.load() != 2 && roofWanted() && !askCeilingsSafely()) {
        g_ceil.state.store(2);
        logWarn("Ceilings: asking the game failed; never asked again. Puddles outside only where the rain falls.");
    }

    if (g_lastTick == 0) { g_lastTick = now; return false; }
    const uint64_t dt = now - g_lastTick;
    if (dt < kIntervalMs) return false;
    g_lastTick = now;
    snapshot(dt);
    return false;
}

}  // namespace
