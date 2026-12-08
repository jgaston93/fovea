#pragma once

// Dead reckoning (D-067): where a remote entity (D-066) has got to since
// its last state, by the algorithm its sender names, as IEEE Std 1278.1-2012
// Annex E defines them (Table E.1, p. 675; the orientation's matrix, E.7.2.4,
// p. 677; the body axes' position integrals, E.7.3.2, pp. 679-680). A
// receiver dead reckons each entity by its own algorithm and draws it there
// (5.3.2.3.3, p. 53; E.4, p. 673). Pure functions: no allocation, no state.

#include "fovea/core/math.hpp"
#include "fovea/core/remote_entities.hpp"

namespace fovea {

struct DeadReckoned {
    DVec3 ecef{0.0};
    DQuat to_ecef{1.0, 0.0, 0.0, 0.0};  // body axes to ECEF
};

// `e` carried on `dt_s` seconds from its state (the algorithm's number as
// DIS's, SISO-REF-010 UID 44):
//   1 static: where it is;
//   2 FPW, 5 FVW: its world velocity (and acceleration), orientation fixed;
//   3 RPW, 4 RVW: likewise, turning at its angular velocity (body axes);
//   6 FPB, 9 FVB: its body velocity (and acceleration) carried along the
//     path its angular velocity turns, orientation fixed;
//   7 RPB, 8 RVB: likewise, turning.
// Frozen, an unknown algorithm (0, or past 9), or dt_s not above 0: where
// it is. The closed forms' coefficients are taken from their Taylor series
// where little has been turned (they cancel there), so a slow turn and none
// are as exact as a fast one.
DeadReckoned dead_reckon(const RemoteEntity& e, double dt_s);

}  // namespace fovea
