#include "scoped_env.hpp"

#include <fstream>
#include <gtest/gtest.h>
#include <tether/net.hpp>
#include <tether/service.hpp>
#include <unistd.h>

namespace fs = std::filesystem;

namespace {

    class ServiceTest : public ::testing::Test {
    protected:
        void SetUp() override { fs::create_directories(config_); }

        void TearDown() override {
            std::error_code ec;
            fs::remove_all(root_, ec);
        }

        const fs::path root_ =
            fs::temp_directory_path() / ("tether-service-" + std::to_string(::getpid()) + "-" +
                                         ::testing::UnitTest::GetInstance()->current_test_info()->name());
        const fs::path config_ = root_ / "config";
        const fs::path unit_ = config_ / "systemd/user/tetherd.service";
    };

    std::string read(const fs::path& path) {
        std::ifstream in(path);
        return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
    }

} // namespace

TEST_F(ServiceTest, RenderTetherdUnitFillsInExecStart) {
    const std::string unit = tether::render_tetherd_unit("/usr/bin/tetherd");

    EXPECT_NE(unit.find("ExecStart=/usr/bin/tetherd"), std::string::npos) << unit;
    EXPECT_EQ(unit.find("__TETHERD_EXEC__"), std::string::npos) << unit;
}

TEST_F(ServiceTest, TheUnitStartsAndStopsWithTheDesktop) {
    const std::string unit = tether::render_tetherd_unit("/usr/bin/tetherd");

    // Not default.target: that is reached before the desktop has exported DISPLAY and XAUTHORITY.
    EXPECT_NE(unit.find("\nWantedBy=graphical-session.target\n"), std::string::npos) << unit;
    EXPECT_NE(unit.find("\nPartOf=graphical-session.target\n"), std::string::npos) << unit;
}

TEST_F(ServiceTest, TheUnitRestartsAfterACrashButNotForever) {
    const std::string unit = tether::render_tetherd_unit("/usr/bin/tetherd");

    EXPECT_NE(unit.find("\nRestart=on-failure\n"), std::string::npos) << unit;
    EXPECT_NE(unit.find("\nStartLimitBurst="), std::string::npos) << unit;
    // Another tetherd holds the lock; the two must agree on how that is said.
    EXPECT_NE(unit.find("\nRestartPreventExitStatus=" + std::to_string(tether::EXIT_ALREADY_RUNNING) + "\n"),
              std::string::npos)
        << unit;
    EXPECT_NE(unit.find("TETHER_LOCK_WAIT="), std::string::npos) << unit;
}

TEST_F(ServiceTest, InstallWritesTheUnitAndUninstallTakesItBack) {
    const auto installed = tether::install_tetherd_service(config_);

    ASSERT_TRUE(installed.errors.empty()) << installed.errors.front();
    EXPECT_TRUE(installed.changed);
    EXPECT_EQ(installed.path, unit_.string());
    ASSERT_TRUE(fs::exists(unit_));
    EXPECT_NE(read(unit_).find("ExecStart="), std::string::npos);

    const auto removed = tether::uninstall_tetherd_service(config_);
    EXPECT_TRUE(removed.errors.empty());
    EXPECT_TRUE(removed.changed);
    EXPECT_FALSE(fs::exists(unit_));
}

// systemctl will not disable a unit whose file is gone, so its links go with it.
TEST_F(ServiceTest, UninstallTakesTheLinksThatEnabledIt) {
    ASSERT_TRUE(tether::install_tetherd_service(config_).errors.empty());
    const fs::path ours = config_ / "systemd/user/graphical-session.target.wants/tetherd.service";
    const fs::path packaged = config_ / "systemd/user/default.target.wants/tetherd.service";
    const fs::path other = config_ / "systemd/user/graphical-session.target.wants/other.service";
    fs::create_directories(ours.parent_path());
    fs::create_directories(packaged.parent_path());
    fs::create_symlink(unit_, ours);
    fs::create_symlink("/usr/lib/systemd/user/tetherd.service", packaged);
    fs::create_symlink("/usr/lib/systemd/user/other.service", other);

    EXPECT_TRUE(tether::uninstall_tetherd_service(config_).changed);
    EXPECT_FALSE(fs::is_symlink(ours));
    EXPECT_TRUE(fs::is_symlink(packaged));
    EXPECT_TRUE(fs::is_symlink(other));
}

TEST_F(ServiceTest, UninstallingWhatWasNeverInstalledIsNotAnError) {
    const auto removed = tether::uninstall_tetherd_service(config_);

    EXPECT_TRUE(removed.errors.empty());
    EXPECT_FALSE(removed.changed);
}

TEST_F(ServiceTest, ExecStartPointsAtTheAppImageWhenRunningFromOne) {
    const tether::testing::ScopedEnv appimage("APPIMAGE", std::string("/opt/tether.AppImage"));

    EXPECT_EQ(tether::tetherd_exec_command(), "/opt/tether.AppImage --daemon");
}

TEST_F(ServiceTest, WhichProgramFindsOnlyWhatIsExecutable) {
    const fs::path bin = root_ / "bin";
    fs::create_directories(bin);
    std::ofstream(bin / "tether-fake") << "#!/bin/sh\n";
    std::ofstream(bin / "tether-data") << "not a program\n";
    fs::permissions(bin / "tether-fake", fs::perms::owner_all);

    const tether::testing::ScopedEnv path("PATH", bin.string());

    EXPECT_EQ(tether::which_program("tether-fake"), (bin / "tether-fake").string());
    EXPECT_TRUE(tether::which_program("tether-data").empty());
    EXPECT_TRUE(tether::which_program("tether-missing").empty());
}
