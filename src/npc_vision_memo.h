#pragma once
#ifndef CATA_SRC_NPC_VISION_MEMO_H
#define CATA_SRC_NPC_VISION_MEMO_H

// Personal fork: NPC vision memo (tools/perf/SWITCHES.md, "Caches"; kill switch
// CATA_NO_NPC_VISION_MEMO=1). npc::assess_danger asks Character::sees about every
// creature in the bubble; each question works out the NPC's sight range three
// times, and each of those its vision threshold: perception, vision modes, night
// vision gear and mutations, the NIGHT_VIS enchantment and the night_vis limb
// score. Only the light level changes between them. And monster::attitude walks the
// NPC's functioning mutations twice per monster, looking each one up by id.
//
// While a scope is alive (one assess_danger call) the NPC remembers:
//  - the light-independent part of get_vision_threshold (the clamped range, a float
//    worked out by the same code in the same order as before);
//  - sight_range() answers, keyed on the exact light level asked about and the
//    ambient light at the NPC's own tile, which sight_range reads;
//  - the mutation_branch of each functioning mutation with ignored_by or
//    anger_relations entries, in the original order (monster::attitude skips the
//    others, so the answer is the same).
// Nothing inside assess_danger changes those inputs except the effect it can add
// when it sees fire nearby; it calls invalidate() after that. With CATA_VERIFY_CACHES
// every hit is recomputed the slow way and compared.
#include <vector>

class Character;
struct mutation_branch;

namespace npc_vision_memo
{
extern bool enabled;

struct memo {
    const Character *who = nullptr;
    bool have_range = false;
    float range = 0.0f;
    // sight_range answers
    static constexpr int sight_slots = 4;
    int sight_count = 0;
    int sight_next = 0;
    float sight_self_light[sight_slots] = {};
    float sight_light[sight_slots] = {};
    int sight_answer[sight_slots] = {};
    // monster::attitude: mutations with ignored_by or anger_relations
    bool have_relations = false;
    std::vector<const mutation_branch *> relations;
};
extern memo *active;

// The memo for `who`, or nullptr when no scope for `who` is open.
inline memo *for_( const Character *who )
{
    return active != nullptr && active->who == who ? active : nullptr;
}

// Open only around code that changes nothing the memo reads for `who`. Nests (an inner
// scope hides the outer one while alive); does nothing when `enabled` is false.
class scope
{
    public:
        explicit scope( const Character &who );
        ~scope();
        scope( const scope & ) = delete;
        scope &operator=( const scope & ) = delete;
        // Forget everything remembered (after something that may change an input).
        void invalidate();
    private:
        memo kept;
        memo *previous = nullptr;
        bool open = false;
};

// The mutations monster::attitude looks at for `who`, from the memo when a scope for
// `who` is open (nullptr otherwise).
const std::vector<const mutation_branch *> *relation_mutations( const Character &who );
} // namespace npc_vision_memo

#endif // CATA_SRC_NPC_VISION_MEMO_H
