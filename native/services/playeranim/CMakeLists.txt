# kiln.playeranim: mods' states in the player's animation graph, merged at boot (native/core/abi/services/kiln_playeranim.h).
# typedb, blob, states, pose_stack_cost, pose_room (pool core), merge and villager are portable (tests/run.sh runs them on the host).
kiln_service(playeranim playeranim.cpp playback.cpp numbers.cpp typedb.cpp blob.cpp states.cpp pose_stack_cost.cpp pose_room.cpp merge.cpp villager.cpp)
