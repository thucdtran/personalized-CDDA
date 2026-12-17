#pragma once
#ifndef CATA_SRC_BUTCHER_STACK_DISPLAY_H
#define CATA_SRC_BUTCHER_STACK_DISPLAY_H

#include <utility>
#include <vector>

#include "map.h"

// The butcher menu's rows: items grouped by tname(), in order of first appearance, each
// with its total count (charges for items counted by charges).  Grouping looks names up
// in a hash map; CATA_NO_BUTCHER_STACK_INDEX=1 compares against every earlier name, as
// before (quadratic in distinct names).
std::vector<std::pair<map_stack::iterator, int>> generate_butcher_stack_display(
            const std::vector<map_stack::iterator> &its );
bool &butcher_stack_index_enabled();

#endif // CATA_SRC_BUTCHER_STACK_DISPLAY_H
