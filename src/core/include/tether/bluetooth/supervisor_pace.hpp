#pragma once

#include <algorithm>
#include <cstdint>
#include <optional>

namespace tether::bluetooth {

    // How often the connection supervisor looks around while something is going on.
    inline constexpr int SUPERVISOR_TICK_SECONDS = 1;
    // And once nothing has been for SUPERVISOR_SETTLE_SECONDS. What BlueZ and the phone report wakes it regardless, so
    // this only paces the timeouts, the shortest of which run to 5 seconds.
    inline constexpr int SUPERVISOR_IDLE_TICK_SECONDS = 5;
    inline constexpr int SUPERVISOR_SETTLE_SECONDS = 20;

    struct SupervisorPace {
        // Since the last change of any kind.
        int64_t quiet_seconds = 0;
        // Something is running that is timed to the second.
        bool busy = false;
        // Seconds until messages are listed again, unset with no MAP session.
        std::optional<int64_t> next_poll_in;
    };

    inline int supervisor_tick_seconds(const SupervisorPace& pace) {
        if (pace.busy || pace.quiet_seconds < SUPERVISOR_SETTLE_SECONDS)
            return SUPERVISOR_TICK_SECONDS;
        const int64_t wait = pace.next_poll_in.value_or(SUPERVISOR_IDLE_TICK_SECONDS);
        return static_cast<int>(std::clamp<int64_t>(wait, SUPERVISOR_TICK_SECONDS, SUPERVISOR_IDLE_TICK_SECONDS));
    }

} // namespace tether::bluetooth
