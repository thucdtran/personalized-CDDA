#pragma once
#ifndef CATA_SRC_FUNGAL_EFFECTS_H
#define CATA_SRC_FUNGAL_EFFECTS_H

#include "coords_fwd.h"

class Creature;

class fungal_effects
{
    public:
        void marlossify( const tripoint_bub_ms &p );
        /** Makes spores at p. source is used for kill counting */
        void create_spores( const tripoint_bub_ms &p, Creature *origin = nullptr );
        void fungalize( const tripoint_bub_ms &p, Creature *origin = nullptr, double spore_chance = 0.0 );

        void spread_fungus( const tripoint_bub_ms &p );
        void spread_fungus_one_tile( const tripoint_bub_ms &p, int growth );

        /** External option FUNGAL_TERRAIN_SPREAD (default true). When false, nothing turns
         *  terrain or furniture fungal at runtime; mapgen-placed fungal terrain is untouched. */
        static bool terrain_spread_enabled();
        /** External option FUNGAL_SPAWNING (default true). When false, fungus creates no new
         *  fungal monsters at runtime (spores, blossoms, walls, hedgerows, tendrils). */
        static bool spawning_enabled();
        /** A chance for fungus to spread by itself: terrain_spread_enabled(), then the
         *  world's fungal spread rate (TUNE_FUNGAL_SPREAD_RATE). */
        static bool terrain_spread_roll();
        /** The same for fungus making a new fungal monster by itself. */
        static bool spawning_roll();
};

#endif // CATA_SRC_FUNGAL_EFFECTS_H
