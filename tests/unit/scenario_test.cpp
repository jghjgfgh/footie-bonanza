// Who is on the pitch, and whose side they are on (DESIGN.md 3.6, 4.1).

#include <doctest/doctest.h>

#include <array>

#include "footie/sim/scenario.h"
#include "footie/sim/simulation.h"

using namespace fb;

TEST_CASE("humans are placed on the side they chose") {
    // Before this, every human went to team 0 whatever the setup screen said —
    // couch players could not oppose each other, and two people online both
    // controlled the home side while the away side played itself.
    SUBCASE("alternating by default") {
        Simulation sim(0x7EA3);
        spawnMatchScene(sim.world(), 2);

        std::array<int, 2> humansPerTeam{0, 0};
        for (auto [entity, human, team] :
             sim.world().registry.view<CHumanControlled, CTeam>().each()) {
            ++humansPerTeam[static_cast<std::size_t>(team.team)];
            // Slot 0 home, slot 1 away: an online host and joiner are opponents.
            CHECK(static_cast<int>(team.team) == human.slot % 2);
        }
        CHECK(humansPerTeam[0] == 1);
        CHECK(humansPerTeam[1] == 1);
    }

    SUBCASE("or both on one side, if that is what was picked") {
        Simulation sim(0x7EA3);
        const std::array<TeamId, kMaxHumanSlots> teams{0, 0, 1, 1};
        spawnMatchScene(sim.world(), 2, teams);

        int home = 0;
        for (auto [entity, human, team] :
             sim.world().registry.view<CHumanControlled, CTeam>().each()) {
            if (team.team == 0) ++home;
        }
        CHECK(home == 2);
    }

    SUBCASE("keepers are never handed to a player") {
        Simulation sim(0x7EA3);
        spawnMatchScene(sim.world(), 4);
        for (auto [entity, human, team] :
             sim.world().registry.view<CHumanControlled, CTeam>().each()) {
            CHECK(team.role != Role::Keeper);
        }
    }
}
