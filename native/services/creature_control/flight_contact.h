// SPDX-License-Identifier: MIT
// A flight's own collision body, and what a flying creature hit. The game sweeps one upright shape a step, made from the
// creature's template. For a flight with a body Kiln hands that step the body's size and turns it with the creature
// inside the game's own sweep, so stopping, sliding and pushing out stay the game's. The body can also say how far above
// the feet the step looks for ground. For a flight somebody reads, the sweep's hits are kept until the next Pre.
// docs/re/flight-body.md.
#pragma once

#include <cstdint>
#include <string>

#include "flight_math.h"
#include "services/kiln_creature_control.h"
#include "services/kiln_world.h"

namespace kcc {

// `stepped`: its step_height is set.
bool valid_flight_body(const KilnFlightBody& body, bool stepped);

// One creature on a flight, for the step after this Pre.
struct InTheAir {
    KilnEntity entity = 0;
    const KilnFlightBody* body = nullptr;  // null: the shape of its template
    bool stepped = false;                  // the body's step_height counts, not the template's
    bool read = false;                     // somebody reads the flight, so its hits are kept
    float rotation[4]{0, 0, 0, 1};         // the creature's whole rotation in this step
    FlightVector velocity{};               // as measured, for a step in which Kiln's velocity doesn't count
};

// At flight_register. The layouts: the guard's FlightBody and Contact rows. Held: by capability policy.
void contact_init(const KilnWorldApi* world, bool body_layout, bool contact_layout, bool body_held, bool step_height_held);
// Once in each server Pre, first: the step that ended is kept for contact_take, the new one starts empty.
void contact_pre(uint64_t epoch, uint64_t step);
// What the creature hit in the step that ended. False: nothing, or nobody read it then.
bool contact_take(KilnEntity entity, KilnFlightContact* out);
void contact_follow(const InTheAir& creature);
// After the Pre's orders. `storage`: the server world's entity storage, by which the hooks know its steps.
void contact_commit(uintptr_t storage);
// On a worker, in the step: Kiln's velocity went into the engine's store for this creature. `turn`: how much of it only
// turns the body about a point of it. That part moves the body into things, but it is no speed of the creature's.
void contact_moves(KilnEntity entity, const FlightVector& velocity, const FlightVector& turn = {});
// Whether a flight's body counts on this build, and why not (KILN_CAP_REASON_NONE: it does).
uint32_t flight_body_state(std::string* why);
// The same for a body's step height, which needs the body.
uint32_t flight_step_height_state(std::string* why);
void contact_reset_for_test();

}  // namespace kcc
