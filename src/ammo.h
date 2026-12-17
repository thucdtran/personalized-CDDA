#pragma once
#ifndef CATA_SRC_AMMO_H
#define CATA_SRC_AMMO_H

#include <set>
#include <string>

#include "translation.h"
#include "type_id.h"

class JsonObject;

class ammunition_type
{
        friend class DynamicDataLoader;
    public:
        ammunition_type();

        std::string name() const;

        const itype_id &default_ammotype() const {
            return default_ammotype_;
        }

        /**
         * Ammo types that some item can fire (directly, or as a gunmod's ammo_modifier),
         * or that a mortar-type terrain or furniture examine action can fire.
         */
        static std::set<ammotype> ammotypes_in_use();

    private:
        translation name_;
        itype_id default_ammotype_;

        static void load_ammunition_type( const JsonObject &jsobj );
        static void reset();
        static void check_consistency();
};

#endif // CATA_SRC_AMMO_H
