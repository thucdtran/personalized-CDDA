#pragma once
#ifndef CATA_SRC_COMBAT_EXERTION_H
#define CATA_SRC_COMBAT_EXERTION_H

// Personal fork: the effort a melee attack, reach attack or dodge logs, from the
// world option COMBAT_EXERTION (times EXTRA_EXERCISE).  The default, 50, is
// COMBAT_EXERCISE (500), so nothing changes unless the option is changed.
float combat_exercise_level();

#endif // CATA_SRC_COMBAT_EXERTION_H
