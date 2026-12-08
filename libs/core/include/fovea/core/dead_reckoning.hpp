#pragma once

// Dead reckoning (D-067): where a remote entity (D-066) has got to since
// its last state, by the motion its sender names, as IEEE Std 1278.1-2012
// Annex E defines its algorithms (Table E.1, p. 675; the orientation's
// matrix, E.7.2.3-4, pp. 676-677; the body axes' position integrals,
// E.7.3.2, pp. 679-680). A receiver dead reckons each entity by its own
// algorithm and draws it there (5.3.2.3.3, p. 53; E.4, p. 673). Pure
// functions: no allocation, no state.

#include "fovea/core/math.hpp"
#include "fovea/core/remote_entities.hpp"

namespace fovea {

struct DeadReckoned {
    DVec3 ecef{0.0};
    DQuat to_ecef{1.0, 0.0, 0.0, 0.0};  // body axes to ECEF
};

// `e` carried on `dt_s` seconds from its state, by its Motion:
//   world axes: P0 + V t (+ 1/2 A t^2, accelerating);
//   body axes: its body velocity (and acceleration) carried along the path
//     its angular velocity turns, whether or not its orientation turns;
//   turning: its orientation turned at its angular velocity (body axes).
// Held, frozen, or dt_s not finite and above 0: where it is. The closed
// forms' coefficients are taken from their Taylor series where little has
// been turned (they cancel there), so a slow turn and none are as exact as
// a fast one.
DeadReckoned dead_reckon(const RemoteEntity& e, double dt_s);

}  // namespace fovea
