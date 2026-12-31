// SPDX-License-Identifier: MIT
// kiln.camera: the soft extra turn of a FREE_ORBIT follow camera (KilnCameraTurn). Pure maths, for every frame.
//
// The view is the player's own orbit, turned further: yaw about the world's up, pitch about the view's right, so a level
// horizon stays level. What the player does with the mouse stays in the orbit; the turn is only added to it.
//
// The way there: a point runs from where the turn is straight to where it is asked to be, at the asked rate, and the turn
// follows that point on a critically damped spring (kTurnSeconds). So it starts and ends softly, is never faster than the
// point and never swings past the end. Another asked value only changes where the point runs to: the turn keeps its speed and
// bends. Every step is exact, also within a frame (the point arrives, the view has rested long enough): the same path at any
// frame rate.
//
// The player's own view counts as moved when it is kStillDegrees away from where it last stood; a slow drag adds up to that,
// a hand that rests on the mouse does not. While it moves, and until it has rested long enough, the turn stands where it is;
// or, with a share of the rate asked for that time (turn_while_looking), the point runs on at that share. Between the two
// rates the point only changes its pace, so the turn keeps its speed there and bends.
#ifndef KILN_CAMERA_TURN_H
#define KILN_CAMERA_TURN_H

#include <algorithm>
#include <cmath>
#include <cstdint>

#include "cam_math.h"
#include "ease.h"
#include "services/kiln_camera.h"

namespace kcam {

constexpr double kTurnSeconds = 0.8;     // how softly it starts and ends (95 % of its speed, and of what is left, after that)
constexpr double kStillDegrees = 0.1;
constexpr double kLeastRest = 0.1;       // seconds: a view that stands still is not seen to do so any sooner
constexpr double kThereDegrees = 1e-4, kThereSpeed = 1e-3;  // as near as nothing: it has arrived
constexpr double kCutDegrees = 90, kCutSpeed = 1500;        // kiln-game-value: not a game value: in one frame, and a second: no mouse, the game shows another camera

struct TurnState {
    KilnCameraLease lease = 0;            // whose (0: nothing kept)
    uint32_t entity = 0;                  // the target the view turns around
    int64_t ns = 0;                       // the frame
    double yaw = 0, pitch = 0;            // how far the view is turned (degrees; to the right, up). Yaw may be past 180
    double yaw_speed = 0, pitch_speed = 0;
    double to_yaw = 0, to_pitch = 0;      // the point that runs ahead of it
    double rate = 0, rest = 0;            // degrees a second and seconds, of the last request that had a turn
    double looking = 0;                   //   and its share of the rate while the view has not rested long enough (0: it stands)
    double was_yaw = 0, was_pitch = 0;    // the turn of the frame before
    double own = 0;                       // the player's own pitch
    Quat seen;                            // the player's own view when it last moved, and
    int64_t moved_ns = 0;                 //   when that was
    bool runs = false;                    // it has rested long enough since then
};

inline double pitch_of(const Quat& q) { return std::asin(std::clamp(rotate(q, {0, 0, 1}).y, -1.0, 1.0)) * (180 / kPi); }
// The angle between two views, in degrees. By the sine's part: exact for the smallest ones too.
inline double apart(const Quat& a, const Quat& b) {
    const Quat d = mul({-a.x, -a.y, -a.z, a.w}, b);
    return std::atan2(length({d.x, d.y, d.z}), std::fabs(d.w)) * (360 / kPi);
}

// How far a turn may take a view whose own pitch is `own`. One that goes back to nothing may always get there.
inline void pitch_room(double own, bool asked, double* down, double* up) {
    *down = -KILN_CAMERA_TURN_MOST_PITCH - own, *up = KILN_CAMERA_TURN_MOST_PITCH - own;
    if (!asked) *down = std::min(*down, 0.0), *up = std::max(*up, 0.0);
}

// `dt` seconds of the way to (yaw, pitch), at `rate` degrees a second.
inline void run_turn(TurnState* s, double yaw, double pitch, double rate, double dt) {
    while (dt > 0) {  // until the point is there, and what is left of the time after that
        const double way = std::hypot(yaw - s->to_yaw, pitch - s->to_pitch), needs = way / rate;
        const bool arrives = needs <= dt;
        const double step = way > 0 ? std::min(dt, needs) : dt;
        const double yaw_rate = way > 0 ? (yaw - s->to_yaw) / way * rate : 0, pitch_rate = way > 0 ? (pitch - s->to_pitch) / way * rate : 0;
        trail(&s->yaw, &s->yaw_speed, s->to_yaw, yaw_rate, step, kTurnSeconds);
        trail(&s->pitch, &s->pitch_speed, s->to_pitch, pitch_rate, step, kTurnSeconds);
        s->to_yaw = arrives ? yaw : s->to_yaw + yaw_rate * step;
        s->to_pitch = arrives ? pitch : s->to_pitch + pitch_rate * step;
        dt -= step;
    }
}

// One frame, `dt` seconds after the last one, with the player's own view at `stock`. `looking`: turn_while_looking.
inline void follow_turn(TurnState* s, const KilnCameraTurn& t, double looking, const Quat& stock, double dt, int64_t now) {
    const bool asked = t.degrees_per_second > 0;
    if (asked) s->rate = t.degrees_per_second, s->rest = t.rests_ms / 1000.0, s->looking = looking;
    const double own = pitch_of(stock), off = apart(s->seen, stock);
    if (off > kCutDegrees && off > kCutSpeed * dt) {  // another camera of the game's
        s->yaw = s->pitch = s->to_yaw = s->to_pitch = 0, s->yaw_speed = s->pitch_speed = 0, s->own = own;
    }
    const bool moved = off > kStillDegrees;
    if (moved) s->seen = stock, s->moved_ns = now, s->runs = false;
    s->was_yaw = s->yaw, s->was_pitch = s->pitch;

    double down, up, was_down, was_up;
    pitch_room(own, asked, &down, &up);
    pitch_room(s->own, asked, &was_down, &was_up);
    // a player who looked further up or down than a turn may go before there was one is led back softly, not at once
    const double under = std::max(0.0, was_down - s->pitch), over = std::max(0.0, s->pitch - was_up);
    s->own = own;

    const double yaw = s->to_yaw + std::remainder((asked ? t.yaw_degrees : 0.0) - s->to_yaw, 360.0);  // the short way round
    const double pitch = std::clamp(asked ? static_cast<double>(t.pitch_degrees) : 0.0, down, up);
    const double rested = static_cast<double>(now - s->moved_ns) / 1e9 - std::max(s->rest, kLeastRest);
    const bool rests = !moved && (s->runs || rested > 0);
    if (s->rate > 0 && (rests || s->looking > 0)) {
        const double full = !rests ? 0 : s->runs ? dt : std::min(dt, rested);  // of this frame: rested long enough
        if (s->looking > 0) run_turn(s, yaw, pitch, s->rate * s->looking, dt - full);
        run_turn(s, yaw, pitch, s->rate, full);
        s->runs = rests;
    } else {
        s->to_yaw = s->yaw, s->to_pitch = s->pitch, s->yaw_speed = s->pitch_speed = 0;
    }

    // the player looks further up or down than there is room for: the turn gives way, and keeps what is left of it
    const double least = down - under, most = up + over;
    if (s->pitch < least) s->pitch = least, s->pitch_speed = std::max(s->pitch_speed, 0.0);
    if (s->pitch > most) s->pitch = most, s->pitch_speed = std::min(s->pitch_speed, 0.0);
    s->to_pitch = std::clamp(s->to_pitch, least, most);

    if (s->to_yaw == yaw && s->to_pitch == pitch && std::hypot(s->yaw - yaw, s->pitch - pitch) < kThereDegrees &&
        std::hypot(s->yaw_speed, s->pitch_speed) < kThereSpeed) {
        s->was_yaw -= yaw - (asked ? t.yaw_degrees : 0.0);  // it is counted from -180 to 180 again
        s->yaw = s->to_yaw = asked ? t.yaw_degrees : 0.0, s->pitch = s->to_pitch = pitch, s->yaw_speed = s->pitch_speed = 0;
    }
    if (std::fabs(s->to_yaw) > 360) {  // round and round
        const double rounds = 360 * std::round(s->to_yaw / 360);
        s->yaw -= rounds, s->to_yaw -= rounds, s->was_yaw -= rounds;
    }
}

// The view at `stock` turned by (yaw, pitch). A turn of nothing is the view itself, bit for bit.
inline Quat turned(const Quat& stock, double yaw, double pitch) {
    if (yaw == 0 && pitch == 0) return stock;
    const double y = radians(yaw) / 2, p = -radians(pitch) / 2;  // about +X a view turns down
    return normalize(mul(mul(Quat{0, std::sin(y), 0, std::cos(y)}, stock), Quat{std::sin(p), 0, 0, std::cos(p)}));
}
inline Quat turned(const Quat& stock, const TurnState& s) { return turned(stock, s.yaw, s.pitch); }

// A view that a blend starts from goes along with this frame's part of the turn, about `pivot`: an update in the middle of
// the way neither stops it nor starts it anew.
inline void swing(Vec3* position, Quat* rotation, const TurnState& s, const Quat& stock, const Vec3& pivot) {
    if (s.yaw == s.was_yaw && s.pitch == s.was_pitch) return;
    const Quat before = turned(stock, s.was_yaw, s.was_pitch);
    const Quat by = normalize(mul(turned(stock, s), Quat{-before.x, -before.y, -before.z, before.w}));
    *position = pivot + rotate(by, *position - pivot);
    *rotation = normalize(mul(by, *rotation));
}

// The render path's: what the last frame that was shown left behind.
class TurnCamera {
public:
    // One frame of `lease`'s request around `entity`. `last_shown`: the last frame drew a camera of ours. `placed`: the target
    // was put somewhere else in this frame. Another camera, another target or another place starts from no turn.
    TurnState follow(const KilnCameraRequest& q, KilnCameraLease lease, uint32_t entity, const Quat& stock, bool last_shown, bool placed, int64_t now) const {
        if (q.profile.rotation_mode != KILN_CAMERA_FREE_ORBIT) return {};
        const bool kept = last_shown && !placed && last_.lease == lease && last_.entity == entity && now >= last_.ns;
        TurnState s = kept ? last_ : TurnState{};
        if (!kept) s.lease = lease, s.entity = entity, s.seen = stock, s.moved_ns = now, s.own = pitch_of(stock);
        const double dt = kept ? static_cast<double>(now - s.ns) / 1e9 : 0;
        s.ns = now;
        follow_turn(&s, q.turn, q.turn_while_looking, stock, dt, now);
        return s;
    }
    // The lease ends: the view it leaves keeps its turn, and the blend takes it away.
    TurnState leave(KilnCameraLease lease, bool last_shown) const { return last_shown && last_.lease == lease ? last_ : TurnState{}; }
    // The frame that was drawn (what the next one goes on from).
    void shown(const TurnState& s) { last_ = s; }

private:
    TurnState last_;
};

}  // namespace kcam
#endif
