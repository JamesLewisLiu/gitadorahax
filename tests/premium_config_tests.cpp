#include "hook_ini.hpp"
#include "premium_config.hpp"
#include "premium_clock.hpp"
#include <windows.h>
#include <fstream>
#include <gtest/gtest.h>

namespace {
class PremiumConfig : public testing::Test {
protected:
    std::filesystem::path ini = std::filesystem::temp_directory_path() /
        ("gitadorahax-session-" + std::to_string(GetCurrentProcessId()) + ".ini");
    void TearDown() override { std::filesystem::remove(ini); }
    premium_config::Settings load(const char* values) {
        std::ofstream(ini) << "[pf_debug]\nenabled=0\n[premium_free]\n" << values << '\n';
        return premium_config::read(ini);
    }
};

TEST(PremiumClock, TurnsAtBothEndpointsAndRespectsStops) {
    for (int mode : {1, 2}) {
        premium_history::ClockCycle cycle;
        int ticks = 54000;
        auto frame = [&](bool pause = false) {
            cycle.before_tick(mode, ticks, pause);
            if (!pause && ticks > 0) --ticks;
        };
        for (int repeat = 0; repeat < 2; ++repeat) {
            for (int n = 53999; n >= 1800; --n) { frame(); ASSERT_EQ(ticks, n); }
            frame(true);
            EXPECT_EQ(ticks, 1800);
            for (int n = 1801; n <= 54000; ++n) { frame(); ASSERT_EQ(ticks, n); }
        }
        ticks = 1800;
        frame(); frame(true);
        EXPECT_EQ(ticks, 1801);
        cycle.reset();
        frame();
        EXPECT_EQ(ticks, 1800);
        frame();
        ticks = 60;
        frame();
        EXPECT_EQ(ticks, 59);
        ticks = 0;
        frame();
        EXPECT_EQ(ticks, 0);
        ticks = 1800;
        cycle.before_tick(0, ticks, false);
        EXPECT_EQ(ticks, 1800);
    }
}

TEST_F(PremiumConfig, DefaultAndOldConfig) {
    EXPECT_TRUE(premium_config::read(ini).enabled);
    auto s = load("core_dir=X:\\missing");
    EXPECT_TRUE(s.enabled);
    EXPECT_EQ(s.max_stages, 64u);
    EXPECT_TRUE(s.cycle_timer);
}
TEST_F(PremiumConfig, PlaylogIsIndependent) {
    EXPECT_TRUE(hook_ini::playlog_enabled(ini));
    EXPECT_FALSE(load("enabled=0").enabled);
    EXPECT_TRUE(hook_ini::playlog_enabled(ini));
    load("enabled=1\n[note_log]\nenabled=0");
    EXPECT_FALSE(hook_ini::playlog_enabled(ini));
    load("enabled=1\n[note_log]\nenabled=0\n[playlog]\nenabled=1");
    EXPECT_TRUE(hook_ini::playlog_enabled(ini));
    EXPECT_EQ(load("max_stages=21\n[playlog]\nenabled=0").max_stages, 21u);
    EXPECT_FALSE(hook_ini::playlog_enabled(ini));
    EXPECT_THROW(load("max_stages=99\n[playlog]\nenabled=1"), std::runtime_error);
    EXPECT_TRUE(hook_ini::playlog_enabled(ini));
    for (auto invalid : {"", "2", "-1", "yes", "1x", "1000000000000000"}) {
        const auto values = std::string("enabled=1\n[playlog]\nenabled=") + invalid;
        EXPECT_TRUE(load(values.c_str()).enabled);
        EXPECT_THROW(hook_ini::playlog_enabled(ini), std::runtime_error);
    }
}
TEST_F(PremiumConfig, ExplicitSettings) {
    EXPECT_FALSE(load("enabled=0\nmax_stages=99").enabled);
    EXPECT_EQ(load("enabled=1\nmax_stages=1").max_stages, 1u);
    EXPECT_EQ(load("max_stages=21").max_stages, 21u);
    EXPECT_EQ(load("max_stages=64").max_stages, 64u);
    EXPECT_FALSE(load("cycle_timer=0").cycle_timer);
    EXPECT_TRUE(load("cycle_timer=1").cycle_timer);
    for (auto invalid : {"cycle_timer=2", "cycle_timer=-1", "enabled=2", "max_stages=0", "max_stages=-1", "max_stages=65", "max_stages=22x"})
        EXPECT_THROW(load(invalid), std::runtime_error);
}
}
