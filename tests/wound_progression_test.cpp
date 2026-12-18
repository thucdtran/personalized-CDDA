#include <set>
#include <string>
#include <vector>

#include "avatar.h"
#include "bodypart.h"
#include "cata_catch.h"
#include "character.h"
#include "damage.h"
#include "player_helpers.h"
#include "type_id.h"
#include "wound.h"

static const bodypart_str_id body_part_arm_l( "arm_l" );

static const damage_type_id damage_bash( "bash" );

static const wound_type_id wound_bruise_bad( "bruise_bad" );
static const wound_type_id wound_bruise_terrible( "bruise_terrible" );
static const wound_type_id wound_bleeding_laceration_medium( "bleeding_laceration_medium" );

// bruise_bad has two progressions (bruise_terrible 70%, bleeding_laceration_medium 50%).
// Once the first progression replaces the old wound, the next one must not dereference
// a wound that no longer exists.
TEST_CASE( "wound_with_multiple_progressions_does_not_crash", "[wounds]" )
{
    REQUIRE( wound_bruise_bad->wound_progression.size() >= 2 );

    clear_avatar();
    Character &u = get_player_character();
    const bodypart_id bp = body_part_arm_l.id();

    int progressed = 0;
    for( int i = 0; i < 400; ++i ) {
        u.remove_all_wounds();
        dealt_damage_instance ddi;
        ddi.set_damage( damage_bash, 20 );
        ddi.bp_hit = bp;

        // Same path as Character::apply_random_wound_from_damage (melee/ranged hits).
        u.apply_wound( bp, wound( wound_bruise_bad, &u, bp.id(), ddi ), ddi );
        u.apply_wound( bp, wound( wound_bruise_bad, &u, bp.id(), ddi ), ddi );

        const std::vector<wound> &wounds = u.wounds_on( body_part_arm_l );
        std::multiset<wound_type_id> types;
        for( const wound &wd : wounds ) {
            types.insert( wd.type );
        }
        if( types.count( wound_bruise_bad ) == 0 ) {
            ++progressed;
            CHECK( wounds.size() == 1 );
            CHECK( ( types.count( wound_bruise_terrible ) + types.count( wound_bleeding_laceration_medium ) )
                   == 1 );
        } else {
            CHECK( types.count( wound_bruise_bad ) == wounds.size() );
        }
    }
    CHECK( progressed > 0 );
    u.remove_all_wounds();
}
