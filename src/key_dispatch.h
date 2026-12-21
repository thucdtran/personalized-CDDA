#pragma once
#ifndef CATA_SRC_KEY_DISPATCH_H
#define CATA_SRC_KEY_DISPATCH_H

#include <algorithm>
#include <cstdint>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

#include "flexbuffer_json.h"

// A table of parsers, each named by a JSON key (key_alpha, and key_beta when has_beta),
// is tried in order until one's check( jo ) passes; a check can only pass when its key is
// a member of jo.  This index lists, for an object, just the parsers its own keys name,
// in table order (alpha before beta), so the first that passes is the one the full scan
// would find (load_perf::json_key_dispatch).
template<typename Parser>
class key_dispatch_index
{
    public:
        // ( index in the table, whether it is the parser's beta key )
        using candidate = std::pair<uint32_t, bool>;

        explicit key_dispatch_index( const std::vector<Parser> &parsers ) {
            for( uint32_t i = 0; i < parsers.size(); ++i ) {
                by_key[parsers[i].key_alpha].emplace_back( i, false );
                if( parsers[i].has_beta ) {
                    by_key[parsers[i].key_beta].emplace_back( i, true );
                }
            }
        }

        std::vector<candidate> candidates( const JsonObject &jo ) const {
            std::vector<candidate> out;
            for( size_t k = 0; k < jo.size(); ++k ) {
                const auto found = by_key.find( jo.key_name( k ) );
                if( found != by_key.end() ) {
                    out.insert( out.end(), found->second.begin(), found->second.end() );
                }
            }
            std::sort( out.begin(), out.end() );
            return out;
        }

    private:
        std::unordered_map<std::string_view, std::vector<candidate>> by_key;
};

#endif // CATA_SRC_KEY_DISPATCH_H
