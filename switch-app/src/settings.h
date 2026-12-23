#pragma once

#include <cstdio>
#include <cstring>
#include <algorithm>
#include <sys/stat.h>

struct UserSettings {
    bool firstLaunchDone = false;
    float sensitivity = 1.0f;
    bool invertY = false;
    bool invertX = false;
    float fov = 70.0f;
    float renderDistance = 400.0f; // 150m..700m (midpoint 425m; previous 295m sits slightly below middle)
    int shadowQuality = 2;         // 0=OFF, 1=LOW(512), 2=MED(1024), 3=HIGH(1536)
    float masterVolume = 0.85f;    // 0.0..1.0
    bool jumpToClimb = true;
    bool frustumCull = true;
    bool showPerfHud = false;
    int maxUnlockedAscent = 0;

    static constexpr const char* kPath = "sdmc:/switch/peak-nx/settings.cfg";

    bool load() {
        FILE* f = std::fopen(kPath, "r");
        if (!f) return false;
        char key[64];
        float val = 0.0f;
        while (std::fscanf(f, "%63[^=]=%f\n", key, &val) == 2) {
            if (std::strcmp(key, "first_launch_done") == 0) firstLaunchDone = (val >= 0.5f);
            else if (std::strcmp(key, "sensitivity") == 0) sensitivity = std::clamp(val, 0.4f, 2.5f);
            else if (std::strcmp(key, "invert_y") == 0) invertY = (val >= 0.5f);
            else if (std::strcmp(key, "invert_x") == 0) invertX = (val >= 0.5f);
            else if (std::strcmp(key, "fov") == 0) fov = std::clamp(val, 55.0f, 95.0f);
            else if (std::strcmp(key, "render_distance") == 0) renderDistance = std::clamp(val, 150.0f, 700.0f);
            else if (std::strcmp(key, "shadow_quality") == 0) shadowQuality = std::clamp(static_cast<int>(val), 0, 3);
            else if (std::strcmp(key, "master_volume") == 0) masterVolume = std::clamp(val, 0.0f, 1.0f);
            else if (std::strcmp(key, "jump_to_climb") == 0) jumpToClimb = (val >= 0.5f);
            else if (std::strcmp(key, "frustum_cull") == 0) frustumCull = (val >= 0.5f);
            else if (std::strcmp(key, "show_perf_hud") == 0) showPerfHud = (val >= 0.5f);
            else if (std::strcmp(key, "max_ascent") == 0) maxUnlockedAscent = std::clamp(static_cast<int>(val), 0, 7);
        }
        std::fclose(f);
        return true;
    }

    void save() const {
        mkdir("sdmc:/switch", 0755);
        mkdir("sdmc:/switch/peak-nx", 0755);
        FILE* f = std::fopen(kPath, "w");
        if (!f) return;
        std::fprintf(f, "first_launch_done=%d\n", firstLaunchDone ? 1 : 0);
        std::fprintf(f, "sensitivity=%.2f\n", sensitivity);
        std::fprintf(f, "invert_y=%d\n", invertY ? 1 : 0);
        std::fprintf(f, "invert_x=%d\n", invertX ? 1 : 0);
        std::fprintf(f, "fov=%.1f\n", fov);
        std::fprintf(f, "render_distance=%.0f\n", renderDistance);
        std::fprintf(f, "shadow_quality=%d\n", shadowQuality);
        std::fprintf(f, "master_volume=%.2f\n", masterVolume);
        std::fprintf(f, "jump_to_climb=%d\n", jumpToClimb ? 1 : 0);
        std::fprintf(f, "frustum_cull=%d\n", frustumCull ? 1 : 0);
        std::fprintf(f, "show_perf_hud=%d\n", showPerfHud ? 1 : 0);
        std::fprintf(f, "max_ascent=%d\n", maxUnlockedAscent);
        std::fflush(f);
        std::fclose(f);
    }
};
